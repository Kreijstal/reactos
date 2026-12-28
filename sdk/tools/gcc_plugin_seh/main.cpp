/*
 * PROJECT:     ReactOS SDK
 * LICENSE:     BSD Zero Clause License (https://spdx.org/licenses/0BSD)
 * PURPOSE:     Helper pragma implementation for pseh library (amd64)
 * COPYRIGHT:   Copyright 2021 Jérôme Gardou
 *              Copyright 2024 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

#include <gcc-plugin.h>
#include <plugin-version.h>
#include <function.h>
#include <tree.h>
#include <c-family/c-pragma.h>
#include <c-family/c-common.h>
#include <tree-pass.h>
#include <context.h>
#include <memmodel.h>
#include <rtl.h>
#include <emit-rtl.h>
#include <diagnostic-core.h>

#include <iostream>
#include <sstream>
#include <unordered_map>
#include <vector>
#include <cstdio>

#if 0 // To enable tracing
#define trace(...) fprintf(stderr, __VA_ARGS__)
#else
#define trace(...)
#endif

#define is_alpha(c) (((c)>64 && (c)<91) || ((c)>96 && (c)<123))

#if defined(_WIN32) || defined(WIN32)
#define VISIBLE __declspec(dllexport)
#else
#define VISIBLE __attribute__((__visibility__("default")))
#endif

#define UNUSED __attribute__((__unused__))

int
VISIBLE
plugin_is_GPL_compatible = 1;

constexpr size_t k_header_statement_max_size = 20000;

struct seh_handler
{
    bool is_except;
    unsigned int line;
};

struct seh_function
{
    bool unwind;
    bool except;
    tree asm_header_text;
    tree asm_header;
    size_t count;
    std::vector<seh_handler> handlers;

    seh_function(struct function* fun)
        : unwind(false)
        , except(false)
        , count(0)
    {
        /* Reserve space for our header statement */
#if 0 // FIXME: crashes on older GCC
        asm_header_text = build_string(k_header_statement_max_size, "");
#else
        char buf[k_header_statement_max_size];
        memset(buf, 0, sizeof(buf));
        asm_header_text = build_string(sizeof(buf), buf);
#endif
        asm_header = build_stmt(fun->function_start_locus, ASM_EXPR, asm_header_text, NULL_TREE, NULL_TREE, NULL_TREE, NULL_TREE);
        ASM_VOLATILE_P(asm_header) = 1;
        add_stmt(asm_header);
    }
};

static std::unordered_map<struct function*, struct seh_function*> func_seh_map = {};

/* Functions with SEH scopes, kept until code generation (see seh_check_pass) */
static std::unordered_map<tree, location_t> seh_decls = {};

/* Whether this source file uses SEH at all */
static bool seh_seen = false;

static
struct seh_function*
get_seh_function()
{
    auto search = func_seh_map.find(cfun);
    if (search != func_seh_map.end())
        return search->second;

    auto seh_fun = new seh_function(cfun);
    func_seh_map.insert({cfun, seh_fun});

    return seh_fun;
}

/*
 * SEH handlerdata is emitted per source function by this plugin.
 * If such a function gets inlined, GCC concatenates multiple handlerdata
 * blocks in the caller's xdata. __C_specific_handler expects one block.
 * Prevent inlining/cloning at the producer side to keep one canonical block.
 */
static
void
mark_seh_function_noinline(void)
{
    tree fndecl = current_function_decl;

    if (fndecl == NULL_TREE)
        return;

    DECL_UNINLINABLE(fndecl) = 1;
    DECL_DECLARED_INLINE_P(fndecl) = 0;
}

static
void
handle_seh_pragma(cpp_reader* UNUSED parser)
{
    tree x, arg, line;
    std::stringstream label_decl;
    bool is_except;

    if (!cfun)
    {
        error("%<#pragma REACTOS seh%> is not allowed outside functions");
        return;
    }

    if ((pragma_lex(&x) != CPP_OPEN_PAREN) ||
        (pragma_lex(&arg) != CPP_NAME) || // except or finally
        (pragma_lex(&x) != CPP_COMMA) ||
        (pragma_lex(&line) != CPP_NUMBER) || // Line number
        (pragma_lex(&x) != CPP_CLOSE_PAREN) ||
        (pragma_lex(&x) != CPP_EOF)
        )
    {
        error("%<#pragma REACTOS seh%> needs two parameters");
        return;
    }

    trace(stderr, "Pragma: %s, %u\n", IDENTIFIER_POINTER(arg), TREE_INT_CST_LOW(line));

    const char* op = IDENTIFIER_POINTER(arg);

    seh_function* seh_fun = get_seh_function();
    if (strcmp(op, "__seh$$except") == 0)
    {
        is_except = true;
        seh_fun->except = true;
    }
    else if (strcmp(op, "__seh$$finally") == 0)
    {
        is_except = false;
        seh_fun->unwind = true;
    }
    else
    {
        error("Wrong argument for %<#pragma REACTOS seh%>. Expected \"except\" or \"finally\"");
        return;
    }
    seh_fun->count++;
    seh_seen = true;

    seh_fun->handlers.push_back({is_except, (unsigned int)TREE_INT_CST_LOW(line)});

    /* Make sure we use a frame pointer. REACTOS' PSEH depends on this */
    cfun->machine->accesses_prev_frame = 1;

    /* Keep handlerdata generation canonical: one SEH block per function. */
    mark_seh_function_noinline();
}

static
void
finish_seh_function(void* event_data, void* UNUSED user_data)
{
    tree fndef = (tree)event_data;
    struct function* fun = DECL_STRUCT_FUNCTION(fndef);

    auto search = func_seh_map.find(fun);
    if (search == func_seh_map.end())
        return;

    /* Get our SEH details and remove us from the map */
    seh_function* seh_fun = search->second;
    func_seh_map.erase(search);

    /*
     * Whether the function also needs C++ exception handling is only known
     * after EH lowering (and inlining), so seh_check_pass checks it.
     */
    seh_decls.insert({fndef, DECL_SOURCE_LOCATION(fndef)});

    /* Update asm statement */
    std::stringstream asm_str;
    /*
     * An __except also gets @unwind, as clang emits it: the handler then
     * sees the EXCEPTION_TARGET_UNWIND call that ends an unwind to it, which
     * __C_specific_handler ignores but a wrapper of it may need.
     */
    asm_str << ".seh_handler __C_specific_handler";
    if (seh_fun->unwind || seh_fun->except)
        asm_str << ", @unwind";
    if (seh_fun->except)
        asm_str << ", @except";
    asm_str << "\n";
    asm_str << "\t.seh_handlerdata\n";
    asm_str << "\t.long " << seh_fun->count << "\n";

    for (auto& handler : seh_fun->handlers)
    {
        /*
         * The scope is [__seh2$$begin_try__, __seh2$$end_try__): the try
         * body only. __C_specific_handler treats an unwind whose target
         * lies inside a scope as ending in that scope, so a scope that also
         * covered the code after the try body (e.g. up to the filter, which
         * GCC places after the function body) would keep the __finally of
         * an inner scope from running when an outer __except of the same
         * function catches. -fno-reorder-blocks (forced in plugin_init)
         * keeps the try body between the two labels.
         */
        asm_str << "\n\t.rva " << "__seh2$$begin_try__" << handler.line; /* Begin of tried code */
        asm_str << "\n\t.rva " << "__seh2$$end_try__" << handler.line; /* End of tried code */
        asm_str << "\n\t.rva " << "__seh2$$filter__" << handler.line; /* Filter function */
        if (handler.is_except)
            asm_str << "\n\t.rva " << "__seh2$$begin_except__" << handler.line; /* Called on except */
        else
            asm_str << "\n\t.long 0"; /* No unwind handler */
    }
    asm_str << "\n\t.seh_code\n";

    strncpy(const_cast<char*>(TREE_STRING_POINTER(seh_fun->asm_header_text)),
            asm_str.str().c_str(),
            TREE_STRING_LENGTH(seh_fun->asm_header_text));

    trace(stderr, "ASM: %s\n", asm_str.str().c_str());

    delete seh_fun;
}

/*
 * A function gets one SEH handler: __C_specific_handler for its scopes, or
 * GCC's personality for its C++ cleanups and catches, not both. Like MSVC
 * (C2712, C2713), refuse functions that need both; this runs after inlining
 * and EH lowering, so it also sees cleanups inlined from callees.
 */
static const pass_data seh_check_pass_data =
{
    RTL_PASS, "seh_check", OPTGROUP_NONE, TV_NONE, 0, 0, 0, 0, 0
};

struct seh_check_pass : rtl_opt_pass
{
    seh_check_pass(gcc::context* ctxt)
        : rtl_opt_pass(seh_check_pass_data, ctxt)
    {
    }

    unsigned int execute(function* fun) final override
    {
        auto search = seh_decls.find(fun->decl);
        if (search == seh_decls.end())
            return 0;
        location_t loc = search->second;
        seh_decls.erase(search);
        if (crtl->uses_eh_lsda)
            error_at(loc, "%qD uses %<__try%> and also needs C++ exception handling "
                     "(objects with destructors, try/catch, or functions inlined with them); "
                     "move the %<__try%> to a separate function", fun->decl);
        return 0;
    }
};

/*
 * The exception dispatcher leaves a try body anywhere, and enters the filter,
 * the __except and the __finally with other registers. GCC knows nothing of
 * these jumps: it may keep a variable that changes in the body in a register,
 * or write it back later. So do what MSVC does: a variable that changes in one
 * of these parts of a function and is used outside of it lives in memory and
 * is always up to date there, as if it was declared volatile.
 */
struct seh_part
{
    size_t begin;
    size_t end;
};

struct seh_scope
{
    size_t body_begin;
    size_t handler_begin;
    bool in_handler;
};

struct seh_variable
{
    std::vector<size_t> uses;
    std::vector<size_t> changes;
};

struct seh_walk
{
    size_t position;
    std::vector<seh_scope> scopes;
    std::vector<seh_part> parts;
    std::unordered_map<tree, seh_variable> variables;
    std::unordered_map<tree, bool> save_exprs;
};

static
void
seh_walk_label(seh_walk* walk, tree label)
{
    if (DECL_NAME(label) == NULL_TREE)
        return;
    const char* name = IDENTIFIER_POINTER(DECL_NAME(label));

    if (strcmp(name, "__seh2$$begin_try__") == 0)
    {
        walk->scopes.push_back({walk->position, 0, false});
        return;
    }
    if (walk->scopes.empty())
        return;

    seh_scope& scope = walk->scopes.back();
    if (strcmp(name, "__seh2$$end_try__") == 0)
    {
        walk->parts.push_back({scope.body_begin, walk->position});
    }
    else if (strcmp(name, "__seh2$$filter_funclet__") == 0)
    {
        scope.handler_begin = walk->position;
    }
    else if (strcmp(name, "__seh2$$begin_except__") == 0)
    {
        /* A __finally has this label too, but no filter in front of it */
        if (scope.handler_begin != 0)
        {
            walk->parts.push_back({scope.handler_begin, walk->position});
            scope.handler_begin = 0;
            scope.in_handler = true;
        }
    }
    else if (strcmp(name, "__seh2$$begin_finally__") == 0)
    {
        scope.handler_begin = walk->position;
        scope.in_handler = true;
    }
    else if (strcmp(name, "__seh2$$leave_scope__") == 0 && scope.in_handler)
    {
        /* The end of the __except or the __finally */
        if (scope.handler_begin != 0)
            walk->parts.push_back({scope.handler_begin, walk->position});
        walk->scopes.pop_back();
    }
}

/* Note a change of the variable that the expression is, or is a part of */
static
void
seh_walk_change(seh_walk* walk, tree expr)
{
    while (expr != NULL_TREE && (handled_component_p(expr) || CONVERT_EXPR_P(expr)))
        expr = TREE_OPERAND(expr, 0);

    if (expr != NULL_TREE && (VAR_P(expr) || TREE_CODE(expr) == PARM_DECL))
        walk->variables[expr].changes.push_back(walk->position);
}

static
tree
seh_walk_tree(tree* tp, int* walk_subtrees, void* data)
{
    seh_walk* walk = (seh_walk*)data;
    tree t = *tp;

    if (TYPE_P(t))
    {
        *walk_subtrees = 0;
        return NULL_TREE;
    }

    walk->position++;
    switch (TREE_CODE(t))
    {
        case LABEL_EXPR:
            seh_walk_label(walk, LABEL_EXPR_LABEL(t));
            break;

        case DECL_EXPR:
            /* A declaration is no use. The BIND_EXPR walks the initial value. */
            *walk_subtrees = 0;
            break;

        case SAVE_EXPR:
            /* Evaluated once, however often it appears */
            if (!walk->save_exprs.insert({t, true}).second)
                *walk_subtrees = 0;
            break;

        case MODIFY_EXPR:
        case INIT_EXPR:
        case PREINCREMENT_EXPR:
        case PREDECREMENT_EXPR:
        case POSTINCREMENT_EXPR:
        case POSTDECREMENT_EXPR:
            seh_walk_change(walk, TREE_OPERAND(t, 0));
            break;

        case ASM_EXPR:
            for (tree out = ASM_OUTPUTS(t); out != NULL_TREE; out = TREE_CHAIN(out))
                seh_walk_change(walk, TREE_VALUE(out));
            break;

        case VAR_DECL:
        case PARM_DECL:
            walk->variables[t].uses.push_back(walk->position);
            break;

        default:
            break;
    }

    return NULL_TREE;
}

static
bool
seh_needs_memory(const seh_walk& walk, const seh_variable& variable)
{
    for (auto change : variable.changes)
    {
        for (auto& part : walk.parts)
        {
            if (change < part.begin || change > part.end)
                continue;
            for (auto use : variable.uses)
            {
                if (use < part.begin || use > part.end)
                    return true;
            }
        }
    }
    return false;
}

static
void
keep_seh_variables_in_memory(void* event_data, void* UNUSED user_data)
{
    tree fndef = (tree)event_data;

    if (!seh_seen || TREE_CODE(fndef) != FUNCTION_DECL || DECL_SAVED_TREE(fndef) == NULL_TREE)
        return;

    seh_walk walk = {};
    walk_tree(&DECL_SAVED_TREE(fndef), seh_walk_tree, &walk, NULL);

    for (auto& item : walk.variables)
    {
        tree decl = item.first;

        if (TREE_THIS_VOLATILE(decl) ||
            DECL_CONTEXT(decl) != fndef ||
            (VAR_P(decl) && (TREE_STATIC(decl) || DECL_EXTERNAL(decl) || DECL_HARD_REGISTER(decl))) ||
            !seh_needs_memory(walk, item.second))
        {
            continue;
        }

        trace("%s: %s\n", IDENTIFIER_POINTER(DECL_NAME(fndef)),
              DECL_NAME(decl) ? IDENTIFIER_POINTER(DECL_NAME(decl)) : "?");
        TREE_THIS_VOLATILE(decl) = 1;
        TREE_SIDE_EFFECTS(decl) = 1;
        DECL_REGISTER(decl) = 0;
    }
}

static
void
register_seh_pragmas(void* UNUSED event_data, void* UNUSED user_data)
{
    c_register_pragma("REACTOS", "seh", handle_seh_pragma);
}

/* Return 0 on success or error code on failure */
extern "C"
VISIBLE
int plugin_init(struct plugin_name_args   *info,  /* Argument infor */
                struct plugin_gcc_version *version)   /* Version of GCC */
{
    if (!plugin_default_version_check (version, &gcc_version))
    {
        std::cerr << "This GCC plugin is for version " << GCCPLUGIN_VERSION_MAJOR << "." << GCCPLUGIN_VERSION_MINOR << "\n";
        return 1;
    }

    /*
     * The scope table describes each try body as one address range, so its
     * basic blocks must stay in source order and in one section.
     */
    flag_reorder_blocks = 0;
    flag_reorder_blocks_and_partition = 0;

    struct register_pass_info check_pass;
    check_pass.pass = new seh_check_pass(g);
    check_pass.reference_pass_name = "final";
    check_pass.ref_pass_instance_number = 1;
    check_pass.pos_op = PASS_POS_INSERT_BEFORE;
    register_callback(info->base_name, PLUGIN_PASS_MANAGER_SETUP, NULL, &check_pass);

    register_callback(info->base_name, PLUGIN_PRAGMAS, register_seh_pragmas, NULL);
    register_callback(info->base_name, PLUGIN_FINISH_PARSE_FUNCTION, finish_seh_function, NULL);
    register_callback(info->base_name, PLUGIN_PRE_GENERICIZE, keep_seh_variables_in_memory, NULL);

    return 0;
}
