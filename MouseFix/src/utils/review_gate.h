#pragma once

#include <stdbool.h>
#include "review_prompt.h"

/* True when the review prompt should be attempted now. Pure so the
   "failed dialog must not burn the one prompt" rule is unit tested. */
bool review_gate_should_attempt(bool prompted,
                                bool attempted_this_run,
                                const ReviewDecisionInput *in);
