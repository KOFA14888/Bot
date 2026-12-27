// Match economy readout (silver earned per match).
//
// There is NO confirmed offset for the account wallet in this build: the offset set in offsets.h was recovered for
// aiming/ESP/buy, and none of those objects carries the silver balance. Rather than inventing one, this module reads
// a chain the operator resolves from their own dump and writes into standoff.cfg:
//
//     econ_chain=libunity.so:<rva>:<+off>[,<+off>...]:<i32|i64>
//
// Until that line exists (or if it fails validation) the feature reports "не настроено" and the Telegram summary
// prints the silver line as unknown. See HANDOFF.md for the recipe that produces <rva> and the offsets.
#pragma once
#include <cstdint>

namespace econ {

// Refreshes the cached value at most once per second. Safe to call from the game tick every frame.
void tick(uint64_t now_ms);

// True only when the chain is configured, resolved and the last read passed validation.
bool ready();

// Last validated balance; 0 when ready() is false (callers must check ready() first).
int64_t silver();

// Difference between the first and the last valid reading of the current match session.
int64_t earned_this_match();
void match_start(int64_t baseline);
void match_end();

// Human-readable state for the menu and the Telegram summary.
const char* status();

}  // namespace econ
