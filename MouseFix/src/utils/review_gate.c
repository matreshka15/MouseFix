#include "review_gate.h"

bool review_gate_should_attempt(bool prompted,
                                bool attempted_this_run,
                                const ReviewDecisionInput *in)
{
	if (prompted || attempted_this_run)
		return false;
	return review_should_prompt(in);
}
