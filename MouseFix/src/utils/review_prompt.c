#include "review_prompt.h"

bool review_should_prompt(const ReviewDecisionInput *in)
{
	if (!in || in->already_prompted)
		return false;

	if (in->cumulative_blocks >= REVIEW_BLOCK_THRESHOLD)
		return true;

	/* A backwards clock would make the subtraction wrap to a huge number and
	   fire the prompt immediately; only count forward time. */
	if (in->first_run_unix_seconds != 0 &&
		in->now_unix_seconds >= in->first_run_unix_seconds)
	{
		uint64_t elapsed = in->now_unix_seconds - in->first_run_unix_seconds;
		if (elapsed / REVIEW_SECONDS_PER_DAY >= REVIEW_DAYS_THRESHOLD)
			return true;
	}

	return false;
}
