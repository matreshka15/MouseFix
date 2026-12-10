#pragma once

#include <stdbool.h>
#include <stdint.h>

/* One prompt after the app has actually filtered 200 accidental clicks. */
#define REVIEW_BLOCK_THRESHOLD 200u

typedef struct
{
	uint64_t cumulative_blocks;    /* filtered clicks, never reset by the user */
	bool already_prompted;
	/* Environment at decision time. The one prompt waits for an idle moment
	   instead of being burned on a menu, a dialog or a held button. */
	bool license_pending;          /* startup Store query still running */
	bool expired;                  /* trial over: the review prompt never shows */
	bool any_button_down;          /* a button is mid-gesture */
	bool any_pending_release;      /* a release is still held back */
	bool modal_open;               /* a menu or dialog is on screen */
} ReviewDecisionInput;

/* True when the review prompt should be shown now. Pure, so it is unit-testable. */
bool review_should_prompt(const ReviewDecisionInput *in);

/* Button id that owns Enter in the review prompt: 2 is the "no thanks" answer,
   so a stray Enter never opens the Store. Pure, so it is unit-testable. */
int review_prompt_default_button(void);

/* True when Esc may close the review prompt without choosing a button. Pure. */
bool review_prompt_allows_escape(void);

/* True when the review prompt should be attempted now. Pure so the
   "failed dialog must not burn the one prompt" rule is unit tested. */
bool review_gate_should_attempt(bool prompted,
                                bool attempted_this_run,
                                const ReviewDecisionInput *in);

/* True when the trigger holds and the user is idle: no menu or dialog, no
   button mid-gesture, no release held back, and the license state is known
   and usable. The prompt is deferred, not dropped, while this is false. */
bool review_gate_can_show(const ReviewDecisionInput *in);
