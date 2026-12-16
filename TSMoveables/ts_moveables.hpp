//
//  ts_moveables.hpp
//  TSMoveables
//
//  Created by Saxon Nicholls on 21/7/2026.
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - umbrella header
//

#ifndef ts_moveables_hpp
#define ts_moveables_hpp

#include "version.hpp"                      // IWYU pragma: export
#include "moveable/atomic.hpp"              // IWYU pragma: export
#include "moveable/mutex.hpp"               // IWYU pragma: export
#include "moveable/spin_lock.hpp"           // IWYU pragma: export
#include "moveable/condition_variable.hpp"  // IWYU pragma: export
#include "moveable/once_flag.hpp"           // IWYU pragma: export
#include "moveable/semaphore.hpp"           // IWYU pragma: export
#include "moveable/latch.hpp"               // IWYU pragma: export
#include "moveable/barrier.hpp"             // IWYU pragma: export
#include "concurrent/circular_buffer.hpp"              // IWYU pragma: export
#include "concurrent/intern_pool.hpp"                  // IWYU pragma: export
#include "concurrent/mpmc_queue.hpp"                   // IWYU pragma: export
#include "concurrent/disruptor.hpp"                    // IWYU pragma: export
#include "concurrent/seqlock.hpp"                      // IWYU pragma: export
#include "concurrent/latest_board.hpp"                 // IWYU pragma: export (the freshest value for each key)
#include "concurrent/hazard_pointer.hpp"               // IWYU pragma: export
#include "interfaces/hazard_reclamation.hpp"           // IWYU pragma: export
#include "interfaces/hazard_reclamation_conformance.hpp" // IWYU pragma: export
#include "concurrent/treiber_stack.hpp"                // IWYU pragma: export
#include "concurrent/michael_scott_queue.hpp"          // IWYU pragma: export
#include "concurrent/harris_michael_list.hpp"          // IWYU pragma: export
#include "concurrent/lock_free_hash_map.hpp"           // IWYU pragma: export
#include "concurrent/lock_free_skip_list.hpp"          // IWYU pragma: export
#include "moveable/atomic_smart_ptr.hpp"               // IWYU pragma: export
#include "concurrent/eventual.hpp"                     // IWYU pragma: export (blocking functions, called without blocking)
#include "moveable/signal.hpp"              // IWYU pragma: export
#include "logging/logger.hpp"                      // IWYU pragma: export
#include "concurrent/thread_pool.hpp"                  // IWYU pragma: export
#include "concurrent/task_group.hpp"                   // IWYU pragma: export
#include "concurrent/parallel_for.hpp"                 // IWYU pragma: export
#include "concurrent/task_graph.hpp"                   // IWYU pragma: export
#include "net/tcp.hpp"                                 // IWYU pragma: export
#include "net/endpoint.hpp"                            // IWYU pragma: export (an address and a port, resolved once)
#include "net/udp.hpp"                                 // IWYU pragma: export (datagrams, unicast and multicast)
#include "utils/constexpr_for.hpp"                    // IWYU pragma: export (forwards to snicholls-core)
#include "event/loop.hpp"                   // IWYU pragma: export (self-disables on Windows)
#include "event/time_master.hpp"                  // IWYU pragma: export (a scheduler on it)
#include "http/server.hpp"                  // IWYU pragma: export (follows the event loop)
#include "http/http2.hpp"                       // IWYU pragma: export (a protocol delegate too)
#include "http/websocket.hpp"                    // IWYU pragma: export (a protocol delegate on it)
#include "http/ws_broadcast_hub.hpp"             // IWYU pragma: export (fan-out over that)
#include "http/websocket_client.hpp"            // IWYU pragma: export (the outbound half)
#include "net/outbound.hpp"                      // IWYU pragma: export (one outbound connection)
#include "net/url.hpp"                           // IWYU pragma: export
#include "concepts/transport_delegate.hpp"       // IWYU pragma: export (transport_delegate's concept twin)
#include "interfaces/transport_delegate_conformance.hpp"// IWYU pragma: export (the kit every transport runs through)
#include "concepts/protocol_delegate.hpp"        // IWYU pragma: export (protocol_delegate's and connection_host's concept twins)
#include "interfaces/protocol_delegate_conformance.hpp" // IWYU pragma: export (the kit every protocol runs through)
#include "concepts/ws_extension.hpp"             // IWYU pragma: export (ws_extension's concept twin)
#include "interfaces/ws_extension_conformance.hpp" // IWYU pragma: export (the kit every WebSocket extension runs through)
#include "concepts/loop_clock.hpp"               // IWYU pragma: export (loop_clock's concept twin)
#include "interfaces/loop_clock_conformance.hpp" // IWYU pragma: export (the kit every loop clock runs through)
#include "concepts/bounded_queue.hpp"            // IWYU pragma: export (bounded_queue's concept twin, and the adapters)
#include "interfaces/bounded_queue_conformance.hpp" // IWYU pragma: export (the kit every bounded queue runs through)
#include "concurrent/synchronized.hpp"                 // IWYU pragma: export
#include "concurrent/synchronized_heterogeneous.hpp"   // IWYU pragma: export
#include "random/os_random_source.hpp"              // IWYU pragma: export (the OS's secure random bytes, core's random_source)
#include "process/global.hpp"                     // IWYU pragma: export

#endif /* ts_moveables_hpp */
