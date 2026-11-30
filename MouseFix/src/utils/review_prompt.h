#pragma once

#include <stdbool.h>
#include <stdint.h>

/* One prompt after the app has actually filtered 200 accidental clicks. */
#define REVIEW_BLOCK_THRESHOLD 200u

typedef struct
{
	uint64_t cumulative_blocks;    /* filtered clicks, never reset by the user */
	bool already_prompted;
} ReviewDecisionInput;

/* True when the review prompt should be shown now. Pure, so it is unit-testable. */
bool review_should_prompt(const ReviewDecisionInput *in);
