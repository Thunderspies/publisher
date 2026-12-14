#ifndef PUBLISHER_GUI_ARGUMENTS_H
#define PUBLISHER_GUI_ARGUMENTS_H

#include <publisher/publisher.h>

/* Platform-independent MSCRT rules for arguments after argv[0]. Spaces and
	* tabs separate arguments; quotes join fragments and backslashes are
	* special before quotes. Unclosed quotes are rejected. No expansion
	* occurs. Input and decoded arguments must be valid UTF-8. Arguments
	* contain at most 65,535 bytes and the array at most 4,096 items.
	* Parse requires text and all outputs. Array/count clear on failure;
	* error_offset is a byte position, including end-of-input for a missing
	* closing quote. Empty text yields no arguments; \"\" yields one empty
	* argument. Strings and array are independently owned malloc storage.
	*/
publisher_status gui_arguments_parse(const char *text, char ***out,
	size_t *count, size_t *error_offset, publisher_error *error);
/* Canonical readable encoding; quote empty values or values containing a
	* space, tab or quote, escaping backslashes before quotes and at the end
	* of quoted values. NULL items is allowed only with zero count. Required
	* out owns malloc storage, even for empty output, or is NULL on failure.
	* Formatting followed by parsing preserves every literal value.
	*/
publisher_status gui_arguments_format(const char *const *items, size_t count,
	char **out, publisher_error *error);
/* Release an owned parsed array and reset both outputs; empty is valid. */
void gui_arguments_free(char ***items, size_t *count);
/* True when any argument contains a byte below 32 or equal to 127. This
	* includes tabs; the UI must preserve such arguments without flattening
	* them into a visually ambiguous single-line field.
	*/
int gui_arguments_exact(const char *const *items, size_t count);

#endif
