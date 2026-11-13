// Drydock ship linter (plan 3.4, Phase 4 task 4D). Host only.
//
//   sim lint SHIP.lua [--json] [--seed N] [--frames N]
//
// The simulator's main() dispatches its `lint` subcommand here with argv[0] = "lint" and argv[1..] the lint
// arguments. Returns the process exit code: 0 clean or warnings only, 1 at least one error finding, 2 usage or I/O.
#pragma once

namespace drydock {

int lint_main(int argc, char** argv);

}  // namespace drydock
