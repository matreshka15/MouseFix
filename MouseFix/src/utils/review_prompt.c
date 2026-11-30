#include "review_prompt.h"

bool review_should_prompt(const ReviewDecisionInput *in)
{
	if (!in || in->already_prompted)
		return false;

	return in->cumulative_blocks >= REVIEW_BLOCK_THRESHOLD;
}
