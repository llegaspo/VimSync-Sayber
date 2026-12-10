/* Read and update Vim and Neovim buffers. */
#include "editor.h"

#include <lauxlib.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Convert Lua tables to Vim lists or dictionaries. */
static void convert_table(lua_State *L, const char *kind)
{
#ifdef VIMSYNC_CLASSIC
    lua_getglobal(L, "vim");
    lua_getfield(L, -1, kind);
    lua_remove(L, -2);
    lua_insert(L, -2);
    lua_call(L, 1, 1);
#else
    (void)L;
    (void)kind;
#endif
}

/* Push the document lines onto the Lua stack. */
static void push_lines(lua_State *L, const char *text)
{
    lua_newtable(L);
    int count = 0;
    const char *line = text;
    while (true) {
        const char *newline = strchr(line, '\n');
        size_t length;
        if (newline != NULL) {
            length = (size_t)(newline - line);
        } else {
            length = strlen(line);
        }
        if (length > 0 && line[length - 1] == '\r') {
            length--;
        }

        lua_pushlstring(L, line, length);
        count++;
        lua_rawseti(L, -2, count);

        if (newline == NULL) {
            break;
        }
        line = newline + 1;
        if (*line == '\0') {
            break;
        }
    }
    convert_table(L, "list");
}

/* Put the Vim function name on the Lua stack. */
static void push_vim_call(lua_State *L, const char *function)
{
    lua_getglobal(L, "vim");
    lua_getfield(L, -1, "call");
    lua_remove(L, -2);
    lua_pushstring(L, function);
}

static void call_vim(lua_State *L, const char *function, const char *types, ...)
{
    push_vim_call(L, function);

    va_list args;
    va_start(args, types);
    for (int i = 0; types[i] != '\0'; i++) {
        if (types[i] == 'i') {
            lua_pushinteger(L, va_arg(args, int));
        } else if (types[i] == 's') {
            lua_pushstring(L, va_arg(args, const char *));
        } else {
            push_lines(L, va_arg(args, const char *));
        }
    }
    va_end(args);

    int arg_count = 1 + (int)strlen(types);
    lua_call(L, arg_count, 1);
}

static long pop_number(lua_State *L)
{
    long value;
    if (lua_isboolean(L, -1)) {
        value = lua_toboolean(L, -1);
    } else {
        value = (long)lua_tointeger(L, -1);
    }
    lua_pop(L, 1);
    return value;
}

static char *pop_string(lua_State *L)
{
    const char *value = lua_tostring(L, -1);
    if (value == NULL) {
        value = "";
    }
    char *copy = strdup(value);
    lua_pop(L, 1);
    if (copy == NULL) {
        luaL_error(L, "Out of memory");
    }
    return copy;
}

static void pop_ignore(lua_State *L)
{
    lua_pop(L, 1);
}

static long list_length(lua_State *L, int index)
{
    push_vim_call(L, "len");
    lua_pushvalue(L, index);
    lua_call(L, 2, 1);
    return pop_number(L);
}

void editor_run_command(lua_State *L, const char *command)
{
    lua_getglobal(L, "vim");
#ifdef VIMSYNC_CLASSIC
    lua_getfield(L, -1, "command");
#else
    lua_getfield(L, -1, "api");
    lua_remove(L, -2);
    lua_getfield(L, -1, "nvim_command");
#endif
    lua_remove(L, -2);
    lua_pushstring(L, command);
    lua_call(L, 1, 0);
}

void editor_print(lua_State *L, const char *message)
{
    lua_getglobal(L, "print");
    lua_pushfstring(L, "VimSync: %s", message);
    lua_call(L, 1, 0);
}

static void set_buffer_number(lua_State *L, int buf, const char *name, int value)
{
    call_vim(L, "setbufvar", "isi", buf, name, value);
    pop_ignore(L);
}

static void set_buffer_string(lua_State *L, int buf, const char *name, const char *value)
{
    call_vim(L, "setbufvar", "iss", buf, name, value);
    pop_ignore(L);
}

static int count_lines(const char *text)
{
    int count = 1;
    for (const char *p = text; *p != '\0'; p++) {
        if (*p == '\n' && p[1] != '\0') {
            count++;
        }
    }
    return count;
}

static bool buffer_has_line(lua_State *L, int buf, int line)
{
    char expression[64];
    snprintf(expression, sizeof(expression), "len(getbufline(%d, %d))", buf, line);
    call_vim(L, "eval", "s", expression);
    return pop_number(L) > 0;
}

int editor_open_shared_tab(lua_State *L, const char *address)
{
    /* Require UTF-8 in the editor. */
    call_vim(L, "eval", "s", "&encoding");
    char *encoding = pop_string(L);
    bool is_utf8 = strcmp(encoding, "utf-8") == 0;
    free(encoding);
    if (!is_utf8) {
        return luaL_error(L, "Set the editor encoding to utf-8 before connecting");
    }

    editor_run_command(L, "noautocmd keepalt tabnew");
    call_vim(L, "bufnr", "s", "%");
    int buf = (int)pop_number(L);

    /* Route writes through BufWriteCmd. */
    editor_run_command(L, "setlocal buftype=acwrite bufhidden=hide noswapfile nomodeline nofixendofline");

    char name[MAX_PATH_LENGTH + 128];
    snprintf(name, sizeof(name), "vimsync://%d/%s", buf, address);
    call_vim(L, "fnameescape", "s", name);
    char *escaped = pop_string(L);
    char command[2 * sizeof(name) + 64];
    snprintf(command, sizeof(command), "silent noautocmd keepalt file %s", escaped);
    free(escaped);
    editor_run_command(L, command);

    snprintf(command, sizeof(command),
             "autocmd VimSyncEvents BufWriteCmd <buffer=%d> lua VimSync.save(%d)", buf, buf);
    editor_run_command(L, command);
    snprintf(command, sizeof(command),
             "autocmd VimSyncEvents BufUnload <buffer=%d> lua VimSync.detach(%d)", buf, buf);
    editor_run_command(L, command);
    return buf;
}

int editor_buffer_is_loaded(lua_State *L, int buf)
{
    call_vim(L, "bufloaded", "i", buf);
    return (int)pop_number(L);
}

char *editor_read_buffer(lua_State *L, int buf, char *error)
{
    /* Use the buffer's line ending format. */
    call_vim(L, "getbufvar", "is", buf, "&fileformat");
    char *format = pop_string(L);
    const char *newline = NULL;
    if (strcmp(format, "unix") == 0) {
        newline = "\n";
    } else if (strcmp(format, "dos") == 0) {
        newline = "\r\n";
    }
    free(format);
    if (newline == NULL) {
        strcpy(error, "Choose unix or dos fileformat");
        return NULL;
    }

    call_vim(L, "getbufvar", "is", buf, "&endofline");
    bool last_line_has_newline = pop_number(L) != 0;

    call_vim(L, "getbufline", "iis", buf, 1, "$");
    int list = lua_gettop(L);
    long line_count = list_length(L, list);

    char *text = malloc(MAX_TEXT_SIZE + 1);
    if (text == NULL) {
        lua_pop(L, 1);
        strcpy(error, "Out of memory");
        return NULL;
    }
    size_t used = 0;

    const char *problem = NULL;
    for (long i = 1; i <= line_count && problem == NULL; i++) {
        lua_pushinteger(L, i);
        lua_gettable(L, list);
        size_t length;
        const char *line = lua_tolstring(L, -1, &length);

        size_t ending_length = 0;
        if (i < line_count || last_line_has_newline) {
            ending_length = strlen(newline);
        }

        /* Reject embedded NUL bytes. */
        bool bad_line = line == NULL ||
                        memchr(line, '\n', length) != NULL ||
                        memchr(line, '\r', length) != NULL ||
                        !is_valid_text(line, length);
        bool too_big = used + length + ending_length > MAX_TEXT_SIZE;

        if (bad_line || too_big) {
            problem = "Buffer exceeds 256 KiB or contains unsupported binary/text characters";
        } else {
            memcpy(text + used, line, length);
            used += length;
            memcpy(text + used, newline, ending_length);
            used += ending_length;
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    if (problem != NULL) {
        strcpy(error, problem);
        free(text);
        return NULL;
    }
    text[used] = '\0';
    return text;
}

void editor_replace_buffer(lua_State *L, int buf, const char *text)
{
    call_vim(L, "setbufline", "iiL", buf, 1, text);
    if (pop_number(L) != 0) {
        luaL_error(L, "Could not replace the shared buffer");
    }

    /* Delete extra lines from the old buffer. */
    int line_count = count_lines(text);
    if (buffer_has_line(L, buf, line_count + 1)) {
        call_vim(L, "deletebufline", "iis", buf, line_count + 1, "$");
        if (pop_number(L) != 0) {
            luaL_error(L, "Could not remove old lines");
        }
    }

    /* Update the buffer's line ending options. */
    size_t length = strlen(text);
    bool ends_with_newline = length > 0 && text[length - 1] == '\n';
    set_buffer_number(L, buf, "&endofline", ends_with_newline);
    if (strstr(text, "\r\n") != NULL) {
        set_buffer_string(L, buf, "&fileformat", "dos");
    } else {
        set_buffer_string(L, buf, "&fileformat", "unix");
    }
    editor_set_modified(L, buf, 0);
}

void editor_set_modified(lua_State *L, int buf, int modified)
{
    set_buffer_number(L, buf, "&modified", modified);
}

/* Return the shared buffer to normal editing. */
void editor_detach_buffer(lua_State *L, int buf)
{
    char command[96];
    snprintf(command, sizeof(command), "autocmd! VimSyncEvents * <buffer=%d>", buf);
    editor_run_command(L, command);
    set_buffer_string(L, buf, "&buftype", "");
    set_buffer_number(L, buf, "&readonly", 1);
}

int editor_start_timer(lua_State *L, int interval_ms, lua_CFunction callback)
{
    /* Repeat until the timer is stopped. */
    push_vim_call(L, "timer_start");
    lua_pushinteger(L, interval_ms);
    lua_pushcfunction(L, callback);
    lua_newtable(L);
    lua_pushinteger(L, -1);
    lua_setfield(L, -2, "repeat");
    convert_table(L, "dict");
    lua_call(L, 4, 1);
    return (int)pop_number(L);
}

void editor_stop_timer(lua_State *L, int timer)
{
    call_vim(L, "timer_stop", "i", timer);
    pop_ignore(L);
}
