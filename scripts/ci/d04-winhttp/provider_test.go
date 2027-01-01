// Copied into the pinned provider's internal/api package for this CI build only.
// No overridden product storage, authentication, authorization or route handlers.
package api

import (
	"bytes"
	"context"
	"crypto/sha256"
	"crypto/tls"
	"database/sql"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/itihey/tikuAdapter/internal/entity"
	"github.com/itihey/tikuAdapter/internal/extensionlogs"
	"github.com/itihey/tikuAdapter/internal/service"
	"gorm.io/gorm"
)

const (
	d04Runtime    = "/d04/runtime"
	d04Socket     = "root@unix(/tmp/d04-ci-mariadb/sql.sock)/"
	d04Owner      = int32(98451)
	d04Token      = "d04-ci-synthetic-owner-only"
	d04ReviewHash = "e9c967cd8432aa719b6f3055548dbd7ec16055b54180ce7198813ba98dfd35d9"
	d04Agreement  = "/api/agreements/"
	d04Log        = "/api/extension-logs/"
)

// Only the matching provider overlay is compiled. The historical build
// predates client_scope and must still exercise its original common head.
type d04Target struct {
	store   service.AgreementStore
	head    entity.AgreementHead
	release entity.AgreementRelease
}

func d04Seed(t *testing.T, db *gorm.DB) int64 {
	t.Helper()
	b, err := os.ReadFile("/d04/review.txt") // tracked public testdata, not a dump or private draft
	if err != nil || len(b) != 5108 || service.AgreementContentHash(string(b)) != d04ReviewHash {
		t.Fatal("D04_CHECK=reviewed_input")
	}
	review := entity.AgreementContent{Version: "v1.1", Summary: "用户协议与必要运行日志告知", Body: string(b)}
	target := d04NativeTarget(t, db)
	d, err := target.store.SaveDraft(0, 0, review)
	if err != nil {
		t.Fatal("D04_CHECK=draft")
	}
	r := target.release
	r.DraftID, r.Revision, r.PublishedAt = d.ID, d.Revision, time.Now().UTC()
	r.Version, r.Summary, r.Body = d.Version, d.Summary, d.Body
	// Synthetic initial state only. Do not call the publication API/service.
	if err := db.Transaction(func(tx *gorm.DB) error {
		if err := tx.Create(&r).Error; err != nil {
			return err
		}
		q := tx.Model(&entity.AgreementHead{}).Where("id = ? AND release_id = ?", target.head.ID, target.head.ReleaseID).Update("release_id", r.ID)
		if q.Error != nil || q.RowsAffected != 1 {
			return fmt.Errorf("expected pristine head")
		}
		return nil
	}); err != nil {
		t.Fatal("D04_CHECK=seed_release")
	}
	selected, err := target.store.Current()
	if err != nil || selected.ID != r.ID || selected.Version != review.Version ||
		selected.Summary != review.Summary || selected.Body != review.Body {
		t.Fatal("D04_CHECK=selected_notice")
	}
	return r.ID
}

// Relay only the native probe's routes, not admin or publication APIs. Capture
// small application responses in memory only. A deliberate first-response
// fault runs AFTER Gin has durably stored and returned its genuine receipt.
type d04Traffic struct {
	sync.Mutex
	router                                                                    http.Handler
	problem                                                                   string
	enroll, accept, withdraw, admission, zero, queued, batches, quota, health int
	confirmed                                                                 bool
	latest                                                                    int
	device                                                                    string
	requestDigest, replyDigest                                                [32]byte
}

func (p *d04Traffic) require(ok bool, stage string) {
	if !ok && p.problem == "" {
		p.problem = stage
	}
}

func (p *d04Traffic) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	p.Lock()
	defer p.Unlock()
	path := r.URL.Path
	key := r.Method + " " + path
	switch key {
	case "POST " + d04Agreement + "devices", "GET " + d04Agreement + "current", "GET " + d04Agreement + "status",
		"GET " + d04Agreement + "decisions", "POST " + d04Agreement + "decisions",
		"GET /api/user/device-quota", "GET /api/search/health",
		"GET " + d04Log + "receipt-policy", "POST " + d04Log + "batches", "POST " + d04Log + "status",
		"POST " + d04Log + "status/admission":
	default:
		p.require(false, "unexpected_route")
		http.NotFound(w, r)
		return
	}
	confirming := p.withdraw == 1 && !p.confirmed && key == "GET "+d04Agreement+"decisions"
	if p.withdraw > 0 && !confirming {
		p.require(false, "post_withdraw_traffic")
	}
	raw, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 64<<10))
	if err != nil {
		p.require(false, "read_request")
		http.Error(w, "bad request", 400)
		return
	}
	r.Body = io.NopCloser(bytes.NewReader(raw))
	ginReply := httptest.NewRecorder()
	p.router.ServeHTTP(ginReply, r)
	out := ginReply.Body.Bytes()
	p.require(ginReply.Code >= 200 && ginReply.Code < 300, "provider_http_non_success")
	if confirming {
		var d service.AgreementDecisionState
		p.confirmed = json.Unmarshal(out, &d) == nil && !d.Accepted && d.Epoch == 2 && d.Version == "v1.1" && d.ContentHash == d04ReviewHash
		p.require(p.confirmed, "withdraw_readback")
	}
	switch key {
	case "GET /api/user/device-quota", "GET /api/search/health":
		p.require(p.admission == 1 && p.device != "" && r.Header.Get("X-Device-Id") == p.device && ginReply.Code == 200, "device_revalidation")
		if path == "/api/user/device-quota" {
			p.quota++
		} else {
			p.health++
		}
	case "POST " + d04Agreement + "devices":
		p.enroll++
		p.require(ginReply.Code == 201, "device_enroll")
	case "POST " + d04Agreement + "decisions":
		var d service.AgreementDecisionState
		valid := json.Unmarshal(out, &d) == nil && d.Version == "v1.1" && d.ContentHash == d04ReviewHash
		switch {
		case valid && d.Accepted && d.Epoch == 1:
			p.accept++
		case valid && !d.Accepted && d.Epoch == 2:
			p.withdraw++
		default:
			p.require(false, "decision_reply")
		}
	case "POST " + d04Log + "status/admission":
		p.admission++
		var a struct {
			Admitted bool
			DeviceID string `json:"deviceId"`
		}
		p.require(json.Unmarshal(out, &a) == nil && a.Admitted && a.DeviceID != "" && r.URL.Query().Get("mode") == "native_browser", "d04_binding")
		p.device = a.DeviceID
	case "POST " + d04Log + "status":
		valid := p.admission == 1 && p.accept == 1 && r.URL.Query().Get("mode") == "native_browser" && r.URL.Query().Get("device_id") == p.device &&
			ginReply.Code == 200 && string(out) == `{"accepted":true}`
		switch string(raw) {
		case `{"queued_batches":0}`:
			p.zero++
			p.latest = 0
			valid = valid && p.queued == 0
		case `{"queued_batches":1}`:
			p.queued++
			p.latest = 1
			valid = valid && p.batches == 0
		default:
			valid = false
		}
		p.require(valid, "native_status")
	case "POST " + d04Log + "batches":
		p.batches++
		var packet struct {
			extensionlogs.Session
			extensionlogs.ReceiptBatch
		}
		var receipt struct {
			Scope    extensionlogs.Session `json:"scope"`
			Batch    string                `json:"batch_id"`
			Accepted []string              `json:"accepted_event_ids"`
		}
		ok := json.Unmarshal(raw, &packet) == nil && json.Unmarshal(out, &receipt) == nil && ginReply.Code == 200 &&
			p.queued == 1 && packet.Mode == "native_browser" && packet.DeviceID == p.device && packet.BatchID != "" &&
			len(packet.Entries) == 1 && packet.Entries[0].Event == "extension.ready" && packet.Entries[0].EventID != "" &&
			receipt.Batch == packet.BatchID && receipt.Scope == packet.Session && len(receipt.Accepted) == 1 && receipt.Accepted[0] == packet.Entries[0].EventID
		p.require(ok, "scoped_receipt")
		switch p.batches {
		case 1:
			p.requestDigest, p.replyDigest = sha256.Sum256(raw), sha256.Sum256(out)
			if ok {
				receipt.Accepted = []string{}
				out, _ = json.Marshal(receipt)
			}
		case 2:
			p.require(p.requestDigest == sha256.Sum256(raw) && p.replyDigest == sha256.Sum256(out), "idempotent_retry")
		default:
			p.require(false, "extra_batch")
		}
	}
	for k, vv := range ginReply.Header() {
		if strings.EqualFold(k, "Content-Length") {
			continue
		}
		for _, v := range vv {
			w.Header().Add(k, v)
		}
	}
	w.WriteHeader(ginReply.Code)
	_, _ = w.Write(out)
}

func d04FreshRouter(t *testing.T, database string) (http.Handler, *gorm.DB) {
	t.Helper()
	if os.Getenv("D04_HOSTED_TEST") != "socket-only-synthetic" {
		t.Skip("requires disposable Linux CI distro")
	}
	wd, _ := os.Getwd()
	dsn := d04Socket + database
	if wd != d04Runtime+"/state/"+database || os.Getenv("SQL_DSN") != dsn {
		t.Fatal("D04_CHECK=isolated_target")
	}
	// Check the socket, engine, database and empty schema BEFORE product migration.
	pre, err := sql.Open("mysql", dsn)
	if err != nil {
		t.Fatal("D04_CHECK=database_open")
	}
	var dbName, version string
	var noTCP, tables int
	err = pre.QueryRow("SELECT DATABASE(),VERSION(),@@skip_networking,(SELECT COUNT(*) FROM information_schema.tables WHERE table_schema=DATABASE())").Scan(&dbName, &version, &noTCP, &tables)
	pre.Close()
	if err != nil || dbName != database || !strings.Contains(version, "MariaDB") || noTCP != 1 || tables != 0 {
		t.Fatal("D04_CHECK=empty_socket_database")
	}
	router, db := newHostAdmissionRouter(t) // actual production manager/migrations and SetAPIRouter
	if err := db.Raw("SELECT DATABASE(), @@skip_networking").Row().Scan(&dbName, &noTCP); err != nil || dbName != database || noTCP != 1 {
		t.Fatal("D04_CHECK=manager_database")
	}
	return router, db
}

func TestHostedD04Provider(t *testing.T) {
	router, db := d04FreshRouter(t, "d04_ci")
	releaseID := d04Seed(t, db)
	tokenID := seedHostAccount(t, db, d04Owner, d04Token, 1)
	pair, err := tls.LoadX509KeyPair(d04Runtime+"/cert.pem", d04Runtime+"/key.pem")
	if err != nil {
		t.Fatal("D04_CHECK=tls_identity")
	}
	p := &d04Traffic{router: router}
	raw, err := net.Listen("tcp4", "127.0.0.1:37441")
	if err != nil {
		t.Fatal("D04_CHECK=loopback_listener")
	}
	server := &http.Server{Handler: p, ReadHeaderTimeout: 8 * time.Second, ReadTimeout: 12 * time.Second, WriteTimeout: 12 * time.Second, IdleTimeout: 15 * time.Second, MaxHeaderBytes: 16 << 10}
	end := make(chan error, 1)
	go func() {
		end <- server.Serve(tls.NewListener(raw, &tls.Config{Certificates: []tls.Certificate{pair}, MinVersion: tls.VersionTLS12, SessionTicketsDisabled: true}))
	}()
	defer server.Close()
	if err := os.WriteFile(d04Runtime+"/ready", []byte("ready\n"), 0600); err != nil {
		t.Fatal("D04_CHECK=ready_file")
	}
	deadline := time.After(5 * time.Minute)
	tick := time.NewTicker(100 * time.Millisecond)
	defer tick.Stop()
wait:
	for {
		select {
		case <-deadline:
			t.Fatal("D04_CHECK=native_completion_timeout")
		case <-end:
			t.Fatal("D04_CHECK=premature_server_exit")
		case <-tick.C:
			if _, err := os.Stat(d04Runtime + "/done"); err == nil {
				break wait
			}
		}
	}
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	if err := server.Shutdown(ctx); err != nil {
		t.Fatal("D04_CHECK=drain")
	}
	if p.problem != "" {
		t.Fatalf("D04_CHECK=%s", p.problem)
	}
	if !p.confirmed || p.quota < 1 || p.quota != p.health || p.enroll != 1 || p.accept != 1 || p.withdraw != 1 || p.admission != 1 || p.queued != 1 || p.zero > 1 || p.batches != 2 {
		t.Fatalf("D04_CHECK=traffic_counts enroll=%d accept=%d withdraw=%d bind=%d q0=%d q1=%d batch=%d", p.enroll, p.accept, p.withdraw, p.admission, p.zero, p.queued, p.batches)
	}
	// Verify committed application state independently of the HTTP observations.
	var bindings []entity.AccountDeviceBinding
	var links []entity.D04DiagnosticDeviceBinding
	var devices []entity.AgreementDevice
	var decisions []entity.AgreementDecision
	var consents []entity.AgreementConsent
	if db.Find(&bindings).Error != nil || db.Find(&links).Error != nil || db.Find(&devices).Error != nil ||
		db.Order("epoch").Find(&decisions).Error != nil || db.Find(&consents).Error != nil ||
		len(bindings) != 1 || len(links) != 1 || len(devices) != 1 || len(decisions) != 2 || len(consents) != 1 {
		t.Fatal("D04_CHECK=durable_cardinality")
	}
	b, l, d := bindings[0], links[0], devices[0]
	if d.UserID == nil || *d.UserID != d04Owner || b.UserID != d04Owner || b.TokenID != tokenID || b.DeviceID != p.device || b.RevokedAt != nil || l.BindingID != b.ID ||
		l.TokenID != tokenID || l.ReleaseID != releaseID || l.ConsentEpoch != 1 || l.BindingGeneration != b.D04Generation || l.AgreementDeviceID != d.ID ||
		consents[0].ReleaseID != releaseID || consents[0].DeviceID != d.ID ||
		decisions[0].DeviceID != d.ID || decisions[0].Epoch != 1 || decisions[0].Action != "accept" ||
		decisions[1].DeviceID != d.ID || decisions[1].Epoch != 2 || decisions[1].Action != "withdraw" {
		t.Fatal("D04_CHECK=current_installation")
	}
	snap, err := extensionlogs.Default.D04StatusSnapshots(d04Owner)
	if err != nil || len(snap) != 1 {
		t.Fatal("D04_CHECK=one_snapshot")
	}
	for id, r := range snap {
		if id == p.device || r.QueuedBatches != p.latest || r.LastError != "" {
			t.Fatal("D04_CHECK=stored_status")
		}
	}
	rows, next, err := extensionlogs.Default.ReadReceipts(ctx, extensionlogs.Filter{UserID: d04Owner}, 3, "")
	if err != nil || next != "" || len(rows) != 1 || rows[0].Mode != "native_browser" || rows[0].Event != "extension.ready" || rows[0].Level != "info" {
		t.Fatal("D04_CHECK=one_durable_receipt")
	}
	t.Log("D04_PROVIDER_PROFILE=" + d04Profile)
	t.Logf("D04_EVIDENCE enroll=1 accept=1 binding=1 status_zero=%d status_queued=1 batch_posts=2 durable_receipts=1 withdraw=1 after_withdraw_diagnostics=0", p.zero)
}
