#include "review_gate.h"

bool review_should_prompt(const ReviewDecisionInput *in)
{
	if (!in || in->already_prompted)
		return false;

	return in->cumulative_blocks >= REVIEW_BLOCK_THRESHOLD;
}

int review_prompt_default_button(void)
{
	return 2;   /* "No thanks": Enter must not open the Store by accident */
}

bool review_prompt_allows_escape(void)
{
	return true;
}

bool review_gate_should_attempt(bool prompted,
                                bool attempted_this_run,
                                const ReviewDecisionInput *in)
{
	if (prompted || attempted_this_run)
		return false;
	return review_should_prompt(in);
}

bool review_gate_can_show(const ReviewDecisionInput *in)
{
	if (!review_should_prompt(in))
		return false;

	return !in->license_pending && !in->expired &&
		   !in->any_button_down && !in->any_pending_release &&
		   !in->modal_open;
}
