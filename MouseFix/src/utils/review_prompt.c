#include "review_prompt.h"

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
