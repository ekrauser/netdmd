// --selftest: checks the socket glue (event_loop.h) against mock sinks over
// loopback sockets, in this process.
#pragma once

namespace sim {

// Runs every check and prints the result on stderr. Returns the process exit
// status: 0 when all passed.
int selfTest();

}  // namespace sim
