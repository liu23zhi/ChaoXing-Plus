/* A distinct message shape and wire version. This branch cannot issue an
   authorization, read general extension storage, supply a path or invoke a URL. */
static BOOL cx_qc_receive(HANDLE pipe, HANDLE stop, CX_QUESTION_CACHE *packet) {
    if (!cx_oc_transfer(pipe, stop, FALSE, &packet->length, sizeof(DWORD), CX_OC_IO_MS)
        || packet->length > CX_QC_MAX) return FALSE;
    packet->revision[CX_QC_REVISION] = 0;
    return cx_oc_transfer(pipe, stop, FALSE, packet->revision, CX_QC_REVISION, CX_OC_IO_MS)
        && (!packet->length || cx_oc_transfer(pipe, stop, FALSE, packet->payload, packet->length, CX_OC_IO_MS))
        && cx_qc_valid(packet);
}

static BOOL cx_qc_send(HANDLE pipe, HANDLE stop, CX_QUESTION_CACHE *packet) {
    return cx_qc_valid(packet)
        && cx_oc_transfer(pipe, stop, TRUE, &packet->length, sizeof(DWORD), CX_OC_IO_MS)
        && cx_oc_transfer(pipe, stop, TRUE, packet->revision, CX_QC_REVISION, CX_OC_IO_MS)
        && (!packet->length || cx_oc_transfer(pipe, stop, TRUE, packet->payload, packet->length, CX_OC_IO_MS));
}

static void cx_qc_serve(CX_ORDINARY_CHANNEL *channel, HANDLE peer) {
    CX_QUESTION_CACHE *pair = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 2 * sizeof(*pair));
    BYTE receipt;
    if (!pair) return;
    if (cx_qc_receive(channel->pipe, channel->stop, pair)
        && WaitForSingleObject(peer, 0) == WAIT_TIMEOUT && WaitForSingleObject(channel->stop, 0) == WAIT_TIMEOUT
        && channel->cache(channel->context, pair, pair+1) && cx_qc_send(channel->pipe, channel->stop, pair+1))
        cx_oc_transfer(channel->pipe, channel->stop, FALSE, &receipt, 1, CX_OC_IO_MS);
    HeapFree(GetProcessHeap(), 0, pair);
}
