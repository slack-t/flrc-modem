#pragma once

// Credits the host may be granted now: free ingress buffers it does not already hold.
// `granted()` and `free_bufs()` read two counters the receive task changes without the
// credit lock: it takes a buffer (free drops) and only then decrements granted.
// So granted is read first: a frame handled between the reads then lowers only `free`,
// and the grant comes out one short (made up next time), never one too many.
template <class Granted, class Free>
int credits_to_grant(Granted granted, Free free_bufs) {
    const int g = granted();
    const int f = free_bufs();
    return f - g;
}
