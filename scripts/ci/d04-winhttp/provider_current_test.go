package api

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"github.com/itihey/tikuAdapter/internal/entity"
	"github.com/itihey/tikuAdapter/internal/extensionlogs"
	"github.com/itihey/tikuAdapter/internal/service"
	"gorm.io/gorm"
)

const d04Profile = "current"

func d04NativeTarget(t *testing.T, db *gorm.DB) d04Target {
	t.Helper()
	const scope = service.AgreementNativeBrowser
	release := requireBuiltInAgreementRelease(t, db, scope)
	return d04Target{
		store:   service.AgreementStore{DB: db, Scope: scope},
		head:    entity.AgreementHead{ID: service.AgreementHeadID(scope), ReleaseID: release.ID},
		release: entity.AgreementRelease{Scope: scope},
	}
}

// Separate process and fresh schema so the default negative control cannot
// supply the installation, account or consent for the later WinHTTP probe.
func TestHostedD04DefaultNotice(t *testing.T) {
	router, db := d04FreshRouter(t, "d04_default")
	seedHostAccount(t, db, d04Owner, d04Token, 1)
	target := d04NativeTarget(t, db)
	device, proof, err := target.store.Enroll()
	if err != nil || device.ClientKind != service.AgreementNativeBrowser {
		t.Fatal("D04_CHECK=default_enrollment")
	}
	cred := service.AgreementCredentials{Authorization: "Bearer " + d04Token, Secret: proof, IP: "127.0.0.1"}
	epoch := int64(0)
	accepted, err := target.store.ApplyDecision(cred, service.AgreementDecisionInput{
		Version: release.Version, ContentHash: service.NativeBrowserAgreementHash, Epoch: &epoch,
		RequestID: "355238ef-3ad8-4384-8b9c-2260538e3181", Action: "accept",
	})
	if err != nil || !accepted.Accepted || accepted.Epoch != 1 || accepted.DeviceID != device.ID {
		t.Fatal("D04_CHECK=default_consent")
	}
	var owner int32
	if err := target.store.WithDiagnosticConsent(cred, func(id int32) error {
		owner = id
		return nil
	}); err != nil || owner != d04Owner {
		t.Fatal("D04_CHECK=default_receipt_capability")
	}
	const id = "11111111-2222-4333-8444-555555555551"
	deny := func(path, body string, status int, code string) {
		t.Helper()
		req := httptest.NewRequest(http.MethodPost, "https://127.0.0.1:37441"+d04Log+path, strings.NewReader(body))
		req.RemoteAddr = "127.0.0.1:41001"
		req.Header.Set("Content-Type", "application/json")
		req.Header.Set("X-Client-Mode", service.AgreementNativeBrowser)
		req.Header.Set("Authorization", cred.Authorization)
		req.Header.Set("X-Agreement-Device", proof)
		out := httptest.NewRecorder()
		router.ServeHTTP(out, req)
		var reply struct{ Code string }
		if out.Code != status || json.Unmarshal(out.Body.Bytes(), &reply) != nil || reply.Code != code {
			t.Fatalf("D04_CHECK=default_denial_%s", code)
		}
	}
	deny("status/admission?mode=native_browser", `{"deviceId":"`+id+`","clientInstance":"22222222-2222-4222-8222-222222222222"}`, http.StatusUnprocessableEntity, "consent_required")
	deny("status?mode=native_browser&device_id="+id, `{"queued_batches":1}`, http.StatusForbidden, "status_notice_required")
	for _, model := range []any{&entity.AccountDeviceBinding{}, &entity.D04DiagnosticDeviceBinding{}} {
		var count int64
		if err := db.Model(model).Count(&count).Error; err != nil || count != 0 {
			t.Fatal("D04_CHECK=default_created_binding")
		}
	}
	if snapshots, err := extensionlogs.Default.D04StatusSnapshots(d04Owner); err != nil || len(snapshots) != 0 {
		t.Fatal("D04_CHECK=default_saved_status")
	}
	t.Log("D04_DEFAULT_V10_DENIED=1")
}
