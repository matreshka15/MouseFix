#pragma once

#include <stdbool.h>
#include "review_prompt.h"

/* True when the review prompt should be attempted now. Pure so the
   "failed dialog must not burn the one prompt" rule is unit tested. */
bool review_gate_should_attempt(bool prompted,
                                bool attempted_this_run,
                                const ReviewDecisionInput *in);

/* True when the trigger holds and the user is idle: no menu or dialog, no
   button mid-gesture, no release held back, and the license state is known
   and usable. The prompt is deferred, not dropped, while this is false. */
bool review_gate_can_show(const ReviewDecisionInput *in);
