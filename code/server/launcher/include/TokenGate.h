/*
 * GhostMP boot gate — validates the server's personal key against the
 * cabinet before any resource or world state spins up, and prints the
 * RAGE:MP-style colored boot banner. Lives entirely in the launcher: no
 * component system, no async event loop required, so it runs first and
 * can refuse to start the server outright.
 */
#pragma once

namespace fx
{
	// Runs the full boot sequence: banner, config summary, token validation.
	// Returns true if the server may proceed to load citizen:server:main;
	// false means the caller must exit immediately (invalid/missing token,
	// or the operator asked for --version/--help, handled upstream already).
	bool RunGhostBootSequence(int argc, char* argv[]);
}
