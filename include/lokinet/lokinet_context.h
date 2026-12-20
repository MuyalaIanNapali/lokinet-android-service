#pragma once

#include "lokinet_export.h"

#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C"
{
#endif

  struct lokinet_context;

  /// allocate a new lokinet context
  struct lokinet_context* EXPORT
  lokinet_context_new();

  /// free a context allocated by lokinet_context_new
  void EXPORT
  lokinet_context_free(struct lokinet_context*);

  /// spawn all the threads needed for operation and start running
  /// return 0 on success
  /// return non zero on fail
  int EXPORT
  lokinet_context_start(struct lokinet_context*);

  /// return 0 if we our endpoint has published on the network and is ready to send
  /// return -1 if we don't have enough paths ready
  /// retrun -2 if we look deadlocked
  /// retrun -3 if context was null or not started yet
  int EXPORT
  lokinet_status(struct lokinet_context*);

  /// wait at most N milliseconds for lokinet to build paths and get ready
  /// return 0 if we are ready
  /// return nonzero if we are not ready
  int EXPORT
  lokinet_wait_for_ready(int N, struct lokinet_context*);

  /// stop all operations on this lokinet context
  void EXPORT
  lokinet_context_stop(struct lokinet_context*);

  /// load a bootstrap RC from memory
  /// return 0 on success
  /// return non zero on fail
  int EXPORT
  lokinet_add_bootstrap_rc(const char*, size_t, struct lokinet_context*);

  /// Keep Lokinet's node database (known routers) in `path`/nodedb so a later start is a warm start
  /// instead of a full bootstrap.  Creates `path` if needed.  No identity key is stored there
  /// unless lokinet_set_keyfile() is also used.  Call before lokinet_context_start().
  /// Without this call nothing is written to disk.
  /// Returns 0, or an errno value (EINVAL, EBUSY if already started, EACCES if not writable, EIO).
  /// Tell Lokinet the device's network changed (new default network, regained connectivity, or
  /// resumed after a long pause).  Drops link sessions bound to the old network and rebuilds
  /// paths.  Safe from any thread; calls within 2 s of the previous one are ignored.  Open stream
  /// tunnel ports stay valid; connections through them may need to be retried.
  void EXPORT
  lokinet_network_changed(struct lokinet_context*);

  /// Start (on != 0) or stop publishing this client's introset, so other Lokinet clients can
  /// reach it by its .loki address (for example for a direct call), only while it needs to be.
  /// Clients start unpublished.  Returns 0, EINVAL, or ENOTCONN if the context isn't running.
  int EXPORT
  lokinet_set_reachable(int on, struct lokinet_context*);

  int EXPORT
  lokinet_set_data_dir(const char* path, struct lokinet_context*);

  /// Number of relays per path (1-8, default 4), as [network]:hops.  Fewer hops lower latency
  /// at the cost of anonymity.  Call before lokinet_context_start().  Returns 0 or an errno.
  int EXPORT
  lokinet_set_path_hops(int hops, struct lokinet_context*);

  /// Number of relays to keep link sessions with, as [router]:min-connections/max-connections
  /// (client defaults 4/6; min >= 4, max >= min and >= 6, both <= 64).  Paths can only start at
  /// an established outbound session that is not a bootstrap node, so more sessions mean more
  /// first-hop choices.  Call before lokinet_context_start().  Returns 0 or an errno.
  int EXPORT
  lokinet_set_router_connections(int min_connections, int max_connections, struct lokinet_context*);

  /// Persist this context's identity (its .loki address) in the key file `path`, creating it on
  /// first use.  For servers and tests only: a client that wants an ephemeral address must NOT
  /// call this.  Call before lokinet_context_start().  Returns 0, or an errno value.
  int EXPORT
  lokinet_set_keyfile(const char* path, struct lokinet_context*);

#ifdef __cplusplus
}
#endif
