#include "serial_menu.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define get cJSON_GetObjectItemCaseSensitive

static const char *string(const cJSON *o, const char *key)
{
    return cJSON_GetStringValue(get(o, key));
}

static const cJSON *choices(const cJSON *s)
{
    const cJSON *options = get(s, "oneOf");
    return options ? options : get(s, "enum");
}

static const cJSON *value_of(const cJSON *option)
{
    return cJSON_IsObject(option) ? get(option, "const") : option;
}

static void display(const serial_menu_io *io, const cJSON *v)
{
    if (cJSON_IsBool(v)) io->write(cJSON_IsTrue(v) ? "On" : "Off");
    else if (cJSON_IsNumber(v)) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%d", v->valueint);
        io->write(buf);
    } else if (cJSON_IsString(v)) {
        // Do not emit terminal escape sequences from remotely supplied names.
        const char *text = v->valuestring;
        bool clean = true;
        for (const unsigned char *p = (const unsigned char *)text; *p; p++)
            if (*p < 32 || *p == 127) clean = false;
        if (clean) io->write(text);
        else io->write("(contains control characters)");
    }
}

static bool number(const char *text, long *out)
{
    char *end;
    errno = 0;
    *out = strtol(text, &end, 10);
    return end != text && !*end && !errno;
}

// The firmware schema uses properties, boolean if/then, and selector dependencies.
static size_t fields(const cJSON *s, cJSON *v, const cJSON **rows, size_t limit)
{
    const cJSON *groups[8] = {get(s, "properties")};
    size_t n = 1, count = 0;
    const cJSON *cond = get(get(s, "if"), "properties");
    bool match = cond != NULL;
    const cJSON *rule;
    cJSON_ArrayForEach(rule, cond)
        if (!cJSON_Compare(get(v, rule->string), get(rule, "const"), true)) match = false;
    if (match) groups[n++] = get(get(s, "then"), "properties");
    cJSON_ArrayForEach(rule, get(s, "dependencies")) {
        const cJSON *branch;
        cJSON_ArrayForEach(branch, get(rule, "oneOf")) {
            const cJSON *props = get(branch, "properties");
            const cJSON *selector = get(props, rule->string);
            if (n < 8 && cJSON_Compare(get(v, rule->string), cJSON_GetArrayItem(get(selector,"enum"),0), true))
                groups[n++] = props;
        }
    }
    for (size_t i = 0; i < n; i++) {
        const cJSON *f;
        cJSON_ArrayForEach(f, groups[i])
            if (count < limit && string(f, "title")) rows[count++] = f;
    }
    return count;
}

static bool replace(cJSON *obj, const char *key, cJSON *v)
{
    if (!v) return false;
    bool ok = get(obj,key) ? cJSON_ReplaceItemInObjectCaseSensitive(obj,key,v) : cJSON_AddItemToObject(obj,key,v);
    if (!ok) cJSON_Delete(v);
    return ok;
}

static void edit(const serial_menu_io *io, cJSON *obj, const cJSON *s)
{
    const char *key = s->string;
    cJSON *old = get(obj,key), *next = NULL;
    const cJSON *options = choices(s);
    char buf[256];
    if (options) {
        int i = 0;
        const cJSON *o;
        cJSON_ArrayForEach(o, options) {
            snprintf(buf,sizeof(buf),"  %d. ",++i);
            io->write(buf);
            display(io, get(o,"title") ? get(o,"title") : value_of(o));
            if (cJSON_Compare(old,value_of(o),true)) io->write(" *");
            io->write("\r\n");
        }
        io->write("Choice (Enter to cancel)> ");
        long index;
        if (!io->read(buf,sizeof(buf),false) || !buf[0]) return;
        if (number(buf,&index) && index >= 1 && index <= i)
            next = cJSON_Duplicate(value_of(cJSON_GetArrayItem(options,index-1)),true);
    } else if (cJSON_IsBool(old)) {
        next = cJSON_CreateBool(!cJSON_IsTrue(old));
    } else {
        io->write(string(s,"title"));
        if (cJSON_IsNumber(old)) {
            snprintf(buf,sizeof(buf)," [%d..%d]",get(s,"minimum")->valueint,get(s,"maximum")->valueint);
            io->write(buf);
        }
        io->write(" (Ctrl-C to cancel)> ");
        if (!io->read(buf,sizeof(buf),cJSON_IsTrue(get(s,"writeOnly")))) return;
        if (cJSON_IsNumber(old)) {
            long x;
            if (number(buf,&x) && x >= get(s,"minimum")->valueint && x <= get(s,"maximum")->valueint)
                next = cJSON_CreateNumber(x);
        } else if (!get(s,"maxLength") || strlen(buf) <= (size_t)get(s,"maxLength")->valueint)
            next = cJSON_CreateString(buf);
        memset(buf,0,sizeof(buf));
    }
    if (!replace(obj,key,next)) io->write("Invalid value.\r\n");
}

static cJSON *new_item(const cJSON *s)
{
    cJSON *obj = cJSON_CreateObject();
    const cJSON *field;
    cJSON_ArrayForEach(field,get(s,"properties")) {
        const cJSON *v = get(field,"default");
        if (!v) v = value_of(cJSON_GetArrayItem(choices(field),0));
        if (!replace(obj,field->string,cJSON_Duplicate(v,true))) {
            cJSON_Delete(obj);
            return NULL;
        }
    }
    return obj;
}

bool serial_menu(cJSON *schema, cJSON *draft, const serial_menu_io *io)
{
    struct level { const cJSON *s; cJSON *v; } stack[12] = {{schema,draft}};
    int depth = 0;
    for (;;) {
        const cJSON *s = stack[depth].s;
        cJSON *v = stack[depth].v;
        bool array = cJSON_IsArray(v);
        bool element = depth && cJSON_IsArray(stack[depth-1].v);
        const cJSON *rows[64];
        int count = array ? cJSON_GetArraySize(v) : (int)fields(s,v,rows,64);
        char line[64];
        io->write("\r\n");
        io->write(string(s,"title") ? string(s,"title") : element ? "Custom output" : "Rover setup");
        io->write("\r\n");
        for (int i=0; i<count; i++) {
            snprintf(line,sizeof(line),"  %d. ",i+1);
            io->write(line);
            if (array) display(io,get(cJSON_GetArrayItem(v,i),"name"));
            else {
                const cJSON *f = rows[i], *val = get(v,f->string);
                io->write(string(f,"title"));
                if (cJSON_IsBool(val) || cJSON_IsString(val) || cJSON_IsNumber(val)) {
                    io->write("  ");
                    const cJSON *o;
                    cJSON_ArrayForEach(o, choices(f))
                        if (get(o,"title") && cJSON_Compare(value_of(o),val,true)) break;
                    if (cJSON_IsTrue(get(f,"writeOnly"))) io->write(val->valuestring[0] ? "(set)" : "(empty)");
                    else display(io,o ? get(o,"title") : val);
                }
            }
            io->write("\r\n");
        }
        if (array) io->write("  A. Add output\r\n");
        if (element) io->write("  D. Delete output\r\n");
        io->write(depth ? "  B. Back\r\n" : "  S. Save and reboot\r\n  Q. Discard unsaved edits\r\n");
        io->write("Selection> ");
        if (!io->read(line,sizeof(line),false)) continue;
        if (depth && (!strcmp(line,"b") || !strcmp(line,"B"))) { depth--; continue; }
        if (!depth && (!strcmp(line,"q") || !strcmp(line,"Q"))) return false;
        if (!depth && (!strcmp(line,"s") || !strcmp(line,"S"))) {
            const char *err = io->save(draft);
            if (!err) return true;
            io->write(err); io->write("\r\n");
            continue;
        }
        if (element && (!strcmp(line,"d") || !strcmp(line,"D"))) {
            cJSON_Delete(cJSON_DetachItemViaPointer(stack[depth-1].v,v));
            depth--;
            continue;
        }
        long index;
        if (array && (!strcmp(line,"a") || !strcmp(line,"A"))) {
            if (count >= get(s,"maxItems")->valueint) { io->write("Output limit reached.\r\n"); continue; }
            cJSON *added = new_item(get(s,"items"));
            if (!cJSON_AddItemToArray(v,added)) { cJSON_Delete(added); continue; }
            stack[++depth] = (struct level){get(s,"items"), added};
        } else if (number(line,&index) && index >= 1 && index <= count) {
            const cJSON *f = array ? get(s,"items") : rows[index-1];
            cJSON *val = array ? cJSON_GetArrayItem(v,index-1) : get(v,f->string);
            if (cJSON_IsArray(val) || cJSON_IsObject(val)) stack[++depth] = (struct level){f,val};
            else edit(io,v,f);
        } else if (*line) io->write("Choose a listed entry.\r\n");
    }
}
