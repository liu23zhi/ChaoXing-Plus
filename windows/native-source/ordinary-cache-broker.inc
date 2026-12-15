/* Only accept the canonical single-field native cache envelope. The UUID
   identifies this extension session, not the disk key. */
static BOOL cx_qc_parse(const char *text, DWORD length, WCHAR *instance, CX_QUESTION_CACHE *packet) {
    const char *p = text, *end = text + length, *begin;
    DWORD i;
    cx_oc_space(&p, end);
    if (!cx_oc_take(&p, end, "{")) return FALSE;
    cx_oc_space(&p, end);
    if (!cx_oc_take(&p, end, "\"questionCacheV1\"")) return FALSE;
    cx_oc_space(&p, end);
    if (!cx_oc_take(&p, end, ":")) return FALSE;
    cx_oc_space(&p, end);
    if (!cx_oc_take(&p, end, "\"") || end - p < CX_OC_UUID + 1 + CX_QC_REVISION + 3) return FALSE;
    for (i = 0; i < CX_OC_UUID; ++i) instance[i] = (BYTE)*p++;
    instance[CX_OC_UUID] = 0;
    if (!cx_oc_uuid(instance) || *p++ != ':') return FALSE;
    CopyMemory(packet->revision, p, CX_QC_REVISION);
    packet->revision[CX_QC_REVISION] = 0;
    p += CX_QC_REVISION;
    if (*p++ != ':') return FALSE;
    begin = p;
    while (p < end && *p != '"') ++p;
    packet->length = (DWORD)(p - begin);
    if (packet->length > CX_QC_MAX || !cx_oc_take(&p, end, "\"")) return FALSE;
    cx_oc_space(&p, end);
    if (!cx_oc_take(&p, end, "}")) return FALSE;
    cx_oc_space(&p, end);
    if (p != end) return FALSE;
    CopyMemory(packet->payload, begin, packet->length);
    return cx_qc_valid(packet);
}

static BOOL cx_qc_broker(HANDLE output, const char *text, DWORD length, const WCHAR *extension) {
    CX_QUESTION_CACHE *packet;
    WCHAR instance[CX_OC_UUID + 1], pipeName[CX_OC_PIPE];
    CX_OC_REQUEST request;
    HANDLE pipe = INVALID_HANDLE_VALUE, peer = NULL;
    ULONG pid = 0;
    BYTE receipt = 1;
    DWORD i, written, count;
    char *frame, *p;
    BOOL ok = FALSE;
    packet = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*packet));
    if (!packet) return FALSE;
    if (!cx_qc_parse(text, length, instance, packet) || !cx_oc_pipe_name(pipeName, instance)) goto done;
    pipe = cx_oc_client(pipeName);
    if (pipe == INVALID_HANDLE_VALUE || !GetNamedPipeServerProcessId(pipe, &pid) || !(peer = cx_oc_peer(pid))) goto done;
    request.version = 2;
    for (i = 0; i < CX_OC_EXTENSION; ++i) request.extension[i] = (char)extension[i];
    for (i = 0; i < CX_OC_UUID; ++i) request.instance[i] = (char)instance[i];
    if (!cx_oc_transfer(pipe, NULL, TRUE, &request, sizeof(request), CX_OC_IO_MS)
        || !cx_qc_send(pipe, NULL, packet) || !cx_qc_receive(pipe, NULL, packet)
        || WaitForSingleObject(peer, 0) != WAIT_TIMEOUT) goto done;
    cx_oc_transfer(pipe, NULL, TRUE, &receipt, 1, CX_OC_IO_MS);
    frame = HeapAlloc(GetProcessHeap(), 0, packet->length + 128);
    if (!frame) goto done;
    p = frame + sizeof(DWORD);
    cx_oc_text(&p, "{\"questionCacheV1\":\"");
    cx_oc_text(&p, packet->revision);
    *p++ = ':';
    CopyMemory(p, packet->payload, packet->length);
    p += packet->length;
    cx_oc_text(&p, "\"}");
    count = (DWORD)(p - frame - sizeof(DWORD));
    CopyMemory(frame, &count, sizeof(count));
    count += sizeof(count);
    ok = WriteFile(output, frame, count, &written, NULL) && written == count;
    HeapFree(GetProcessHeap(), 0, frame);
done:
    if (peer) CloseHandle(peer);
    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    HeapFree(GetProcessHeap(), 0, packet);
    return ok;
}
