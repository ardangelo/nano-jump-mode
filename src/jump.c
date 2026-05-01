/**************************************************************************
 *   jump.c  --  This file is part of GNU nano.                           *
 *                                                                        *
 *   Copyright (C) 2026 Free Software Foundation, Inc.                    *
 *                                                                        *
 *   GNU nano is free software: you can redistribute it and/or modify     *
 *   it under the terms of the GNU General Public License as published    *
 *   by the Free Software Foundation, either version 3 of the License,    *
 *   or (at your option) any later version.                               *
 *                                                                        *
 *   GNU nano is distributed in the hope that it will be useful,          *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty          *
 *   of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.              *
 *   See the GNU General Public License for more details.                 *
 *                                                                        *
 *   You should have received a copy of the GNU General Public License    *
 *   along with this program.  If not, see https://gnu.org/licenses/.     *
 *                                                                        *
 **************************************************************************/

#include "prototypes.h"

#include <ctype.h>
#include <string.h>

#define MAX_JUMP_DEPTH  10

static const char *default_label_chars =
						"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

char *jump_mode_label_chars = NULL;

/* A visible candidate location. */
typedef struct jumpnode {
	linestruct *line;
		/* The file line that contains the candidate. */
	size_t index;
		/* The byte index of the candidate in the line. */
	size_t column;
		/* The zero-based display column of the candidate in the line. */
	int row;
		/* The row on the edit window where the candidate is displayed. */
	int screen_col;
		/* The column within the editable text area, excluding the margin. */
	struct jumpnode *next;
		/* The next candidate with the same label. */
} jumpnode;

typedef struct rowinfo {
	linestruct *line;
	size_t leftedge;
} rowinfo;

/* Return the configured label characters, or the default set. */
static const char *labels(void)
{
	return (jump_mode_label_chars && *jump_mode_label_chars) ?
						jump_mode_label_chars : default_label_chars;
}

/* Append a copy of the given node to the given linked list. */
static void append_node(const jumpnode *node, jumpnode **head, jumpnode **tail)
{
	jumpnode *addition = nmalloc(sizeof(jumpnode));

	*addition = *node;
	addition->next = NULL;

	if (*head == NULL)
		*head = addition;
	else
		(*tail)->next = addition;

	*tail = addition;
}

/* Free all candidate lists in the given arrays. */
static void free_candidates(jumpnode **heads, jumpnode **tails, size_t count)
{
	for (size_t index = 0; index < count; index++) {
		jumpnode *node = heads[index];

		while (node != NULL) {
			jumpnode *discard = node;

			node = node->next;
			free(discard);
		}

		heads[index] = NULL;
		tails[index] = NULL;
	}
}

/* Read one keystroke from the prompt bar.  Return 0 for Cancel, -1 for an
 * unsupported key, or a printable byte. */
static int prompt_for_character(const char *question)
{
	int width = 16;
	int oldmenu = currmenu;
	int kbinput;
	functionptrtype function;

	if (!ISSET(NO_HELP)) {
		const keystruct *cancelshortcut = first_sc_for(MYESNO, do_cancel);

		if (COLS < 32)
			width = COLS / 2;

		blank_bottombars();
		wmove(footwin, 1, 0);
		post_one_key(cancelshortcut->keystr, _("Cancel"), width);
	}

	wattron(footwin, interface_color_pair[PROMPT_BAR]);
	mvwprintw(footwin, 0, 0, "%*s", COLS, " ");
	mvwaddnstr(footwin, 0, 0, question, actual_x(question, COLS - 1));
	wattroff(footwin, interface_color_pair[PROMPT_BAR]);
	wnoutrefresh(footwin);

	currmenu = MYESNO;
	kbinput = get_kbinput(footwin, VISIBLE);
	function = func_from_key(kbinput);
	currmenu = oldmenu;
	blank_statusbar();
	bottombars(oldmenu);
	wnoutrefresh(footwin);

#ifndef NANO_TINY
	if (kbinput == THE_WINDOW_RESIZED) {
		regenerate_screen();
		return -1;
	}

	if (kbinput == START_OF_PASTE) {
		kbinput = get_kbinput(footwin, BLIND);
		while (get_kbinput(footwin, BLIND) != END_OF_PASTE)
			;
	}
#endif

	if (function == do_cancel)
		return 0;
	else if (' ' <= kbinput && kbinput <= '~')
		return kbinput;
	else
		return -1;
}

/* Gather the file lines and starting columns that are currently visible. */
static int collect_visible_rows(rowinfo *rows)
{
	linestruct *line = openfile->edittop;
	size_t leftedge = openfile->firstcolumn;
	int row = 0;

	while (row < editwinrows && line != NULL) {
		rows[row].line = line;
		rows[row].leftedge = leftedge;
		row++;

#ifndef NANO_TINY
		if (ISSET(SOFTWRAP)) {
			linestruct *nextline = line;
			size_t nextedge = leftedge;

			if (go_forward_chunks(1, &nextline, &nextedge) > 0)
				break;

			line = nextline;
			leftedge = nextedge;
		} else
#endif
		{
			line = line->next;
			leftedge = 0;
		}
	}

	return row;
}

/* Return TRUE when the character at pointer is a jump candidate. */
static bool is_candidate_start(const char *pointer, bool previous_was_word)
{
	return ISSET(JUMP_INSIDE) ||
			(!previous_was_word && isalnum((unsigned char)*pointer));
}

/* Overlay a label for a candidate on the edit window. */
static void paint_label(int row, int screen_col, char label)
{
	int attribute = ISSET(JUMP_NOCOLOR) ? A_REVERSE :
						interface_color_pair[SPOTLIGHTED];

	wattron(midwin, attribute);
	mvwaddch(midwin, row, margin + screen_col, label);
	wattroff(midwin, attribute);
}

/* Highlight all visible occurrences of the head character. */
static int highlight_character(char head, jumpnode **heads, jumpnode **tails,
														size_t label_count)
{
	const char *labelset = labels();
	rowinfo rows[editwinrows];
	int row_count = collect_visible_rows(rows);
	int highlighted = 0;
	size_t label = 0;
	bool previous_was_word = FALSE;
	linestruct *previous_line = NULL;

	for (int row = 0; row < row_count; row++) {
		const char *data = rows[row].line->data;
		size_t leftedge = rows[row].leftedge;
		size_t rightedge = leftedge + editwincols;
		size_t column = 0;
		size_t index = 0;

		if (rows[row].line != previous_line)
			previous_was_word = FALSE;

		while (data[index] != '\0') {
			size_t char_column = column;
			int charlen = advance_over(data + index, &column);

			if (leftedge <= char_column && char_column < rightedge &&
								tolower((unsigned char)data[index]) == head &&
								is_candidate_start(data + index, previous_was_word)) {
				jumpnode candidate = { rows[row].line, index, char_column,
										row, (int)(char_column - leftedge), NULL };

				paint_label(row, candidate.screen_col, labelset[label]);
				append_node(&candidate, &heads[label], &tails[label]);

				label = (label + 1) % label_count;
				highlighted++;
			}

			previous_was_word = isalnum((unsigned char)data[index]);
			index += charlen;
		}

		previous_line = rows[row].line;
	}

	wnoutrefresh(midwin);
	return highlighted;
}

/* Highlight a previously selected subset of candidates. */
static int highlight_subset(jumpnode *subset, jumpnode **heads, jumpnode **tails,
														size_t label_count)
{
	const char *labelset = labels();
	int highlighted = 0;
	size_t label = 0;

	while (subset != NULL) {
		paint_label(subset->row, subset->screen_col, labelset[label]);
		append_node(subset, &heads[label], &tails[label]);

		label = (label + 1) % label_count;
		highlighted++;
		subset = subset->next;
	}

	wnoutrefresh(midwin);
	return highlighted;
}

/* Translate a typed label into an index in the configured label set. */
static int label_index_for(int typed, int highlighted)
{
	const char *match = strchr(labels(), typed);

	if (match == NULL)
		return -1;

	int index = (int)(match - labels());

	return (index < highlighted) ? index : -1;
}

/* Move the cursor to the given candidate. */
static void jump_to(const jumpnode *target)
{
	linestruct *was_current = openfile->current;

	if (ISSET(JUMP_CENTER)) {
		goto_line_and_column(target->line->lineno, target->column + 1, FALSE);
		adjust_viewport(CENTERING);
		refresh_needed = TRUE;
	} else {
		openfile->current = target->line;
		openfile->current_x = target->index;
		openfile->placewewant = target->column;
		edit_redraw(was_current, STATIONARY);
	}
}

/* Enter jump mode: label visible occurrences of a typed character, accept a
 * label, and move the cursor to the selected occurrence. */
void do_jump(void)
{
	size_t label_count = strlen(labels());
	jumpnode **heads;
	jumpnode **tails;
	jumpnode *saved_head = NULL;
	jumpnode *saved_tail = NULL;
	jumpnode *target = NULL;
	int head;
	int highlighted = 0;
	int depth = 0;

	if (label_count == 0) {
		statusbar(_("Jump mode needs at least one label character"));
		return;
	}

	head = prompt_for_character(_("Head char: "));
	head = (head > 0) ? tolower((unsigned char)head) : head;

	if (head == 0) {
		statusbar(_("Cancelled"));
		return;
	} else if (head < 0) {
		statusbar(_("Jump mode: unprintable character"));
		return;
	} else if (head == ' ') {
		statusbar(_("Jump mode does not jump to spaces"));
		return;
	}

	heads = nmalloc(label_count * sizeof(jumpnode *));
	tails = nmalloc(label_count * sizeof(jumpnode *));
	for (size_t index = 0; index < label_count; index++) {
		heads[index] = NULL;
		tails[index] = NULL;
	}

	while (depth < MAX_JUMP_DEPTH) {
		if (saved_head == NULL)
			highlighted = highlight_character(head, heads, tails, label_count);
		else {
			highlighted = highlight_subset(saved_head, heads, tails, label_count);
			free_candidates(&saved_head, &saved_tail, 1);
		}

		if (highlighted <= 0) {
			statusbar(_("Jump mode: no candidate"));
			break;
		}

		if (highlighted == 1) {
			target = heads[0];
			break;
		}

		int selection = prompt_for_character(_("Select: "));

		if (selection == 0) {
			statusbar(_("Cancelled"));
			break;
		} else if (selection < 0) {
			statusbar(_("Jump mode: unprintable character"));
			break;
		}

		int chosen = label_index_for(selection, highlighted);

		if (chosen < 0 || heads[chosen] == NULL) {
			statusbar(_("Jump mode: no such candidate"));
			break;
		}

		if ((size_t)highlighted > label_count) {
			jumpnode *node = heads[chosen];

			while (node != NULL) {
				append_node(node, &saved_head, &saved_tail);
				node = node->next;
			}

			free_candidates(heads, tails, label_count);
			edit_refresh();
			depth++;
			continue;
		}

		target = heads[chosen];
		break;
	}

	if (depth >= MAX_JUMP_DEPTH)
		statusbar(_("Jump mode: too many candidates"));

	edit_refresh();

	if (target != NULL)
		jump_to(target);

	free_candidates(heads, tails, label_count);
	free_candidates(&saved_head, &saved_tail, 1);
	free(heads);
	free(tails);
}
