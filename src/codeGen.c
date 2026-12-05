#include "tree.h"
#include "type.h"
#include "code.h"
#include "debuger.h"
#include "printer.h"
#include "compiler.h"

// forward declarations
static ccKind genAst(ccContext ctx, astn ast, ccKind get);
static ccKind genVariable(ccContext ctx, symn variable, ccKind get, astn ast);
static int genFunction(ccContext ctx, symn fun);

/// Compile time evaluation of a constant expression: the bytecode is generated, executed, then discarded.
struct evalContextRec {
	struct dbgContextRec dbg;       // monitor of the execution, must be the first member
	struct evalContextRec *outer;   // enclosing evaluation
	int depth;                      // nesting level of the evaluation
	symn variable;                  // static variable initialized by the evaluation
	astn ast;                       // expression to be evaluated
	symn callee;                    // function to be invoked, the others are only referenced

	size_t begin;                   // offset of the first instruction
	size_t halt;                    // offset of the last instruction
	size_t limit;                   // end of the constants: strings, types, ...
	uint32_t *base;                 // base of the stack
	size_t steps;                   // executed instructions

	size_t resultSize;              // size of the result on the stack
	vmValue result;                 // value of the expression
	vmError error;                  // the reason why the expression is not a constant
	int done;                       // the expression is evaluated

	// state of the code generator, to be restored after the evaluation
	struct {
		unsigned char *beg;
		size_t pc, px, ss;
		size_t jumps;
		const char *file;
		int line;
		int errors;
		int silenced;
		dbgContext dbg;
		symn main;
		void *nfc;
	} state;

	// generated functions and local variables, to be restored after the evaluation
	int savedCount;
	struct {
		symn sym;
		size_t offs;
		size_t size;
	} saved[maxEvalSymbols];
};

/// Nested evaluations are needed only for `static if`, give up folding the other expressions.
static inline int canFold(ccContext ctx) {
	return ctx->eval == NULL || ctx->eval->depth < maxFoldDepth;
}

/// Check if the argument is the alias of a value without an address: `Enum.value`, `inline c = 3;`
static int isInlineValue(astn arg) {
	for (int depth = 0; arg != NULL && depth < maxTokenCount; depth += 1) {
		switch (arg->kind) {
			default:
				return 1;

			case OPER_idx:
			case OPER_adr:
			case PNCT_dot3:
				return 0;

			case TOKEN_any:
			case TOKEN_val:
				// "string constants" have an address
				return !isIndirect(arg->type);

			case OPER_fnc:
				if (arg->op.lhso != NULL || arg->op.rhso == NULL) {
					// result of a function
					return 1;
				}
				// parenthesised expression or implicit cast: `(Enum)(1)`
				arg = arg->op.rhso;
				break;

			case OPER_dot: {
				symn member = linkOf(arg->op.rhso, 0);
				if (member == NULL || !isStatic(member)) {
					// member of a variable
					return 0;
				}
				arg = arg->op.rhso;
				break;
			}

			case TOKEN_var: {
				symn link = arg->id.link;
				if (link == NULL || !isInline(link) || isInvokable(link) || link->init == NULL) {
					// variable, function or typename
					return 0;
				}
				arg = link->init;
				break;
			}
		}
	}
	return 0;
}

/// Check whether an expression can safely read an aliased argument without modifying it.
static int isReadOnlyExpr(astn ast) {
	for (; ast != NULL; ast = ast->next) {
		switch (ast->kind) {
			case TOKEN_val:
			case TOKEN_var:
				break;

			case OPER_fnc: {
				symn function = linkOf(ast->op.lhso, 0);
				if (function == NULL || !isTypename(function) || !isReadOnlyExpr(ast->op.rhso)) {
					return 0;
				}
				break;
			}

			case OPER_adr:
			case ASGN_set:
			case ASGN_mul:
			case ASGN_div:
			case ASGN_mod:
			case ASGN_add:
			case ASGN_sub:
			case ASGN_shl:
			case ASGN_shr:
			case ASGN_and:
			case ASGN_xor:
			case ASGN_ior:
				return 0;

			default: {
				const int args = token_tbl[ast->kind].args;
				if (args == 1 && !isReadOnlyExpr(ast->op.rhso)) {
					return 0;
				}
				if (args == 2 &&
					(!isReadOnlyExpr(ast->op.lhso) || !isReadOnlyExpr(ast->op.rhso))) {
					return 0;
				}
				if (args == 0) {
					return 0;
				}
				break;
			}
		}
	}
	return 1;
}

static inline int isTypeCast(symn sym) {
	if (sym->params == NULL || sym->tag == NULL) {
		return 0;
	}
	// the name of the function is the name of the returned type
	return sym->params->type->name == sym->tag->id.name;
}

/// Utility function to use the correct opcode in 32/64 bit
static inline vmOpcode vmSelect(vmOpcode opc32, vmOpcode opc64) {
	return vm_ref_size == 8 ? opc64 : opc32;
}

/// Utility function to get the absolute position on stack, of a relative offset
static inline size_t stkOffset(rtContext ctx, size_t size) {
	logif(size > ctx->_size, "Error(expected: %d, actual: %d)", ctx->_size, size);
	return padOffset(size, vm_stk_align) + ctx->vm.ss * vm_stk_align;
}

/// Emit an offset: address or index (32 or 64 bit based on vm size)
static inline size_t emitOffs(rtContext ctx, size_t value) {
	vmValue arg = {0};
	arg.i64 = value;
	return emitOpc(ctx, vmSelect(opc_lc32, opc_lc64), arg);
}

static inline void addJump(ccContext ctx, size_t offs, ccToken kind, astn node) {
	jumpToFix jmp = insBuff(&ctx->jumps, ctx->jumps.cnt, NULL);
	if (jmp == NULL) {
		fatal(ERR_INTERNAL_ERROR);
		return;
	}
	jmp->kind = kind;
	jmp->offs = offs;
	jmp->node = node;
}
static inline void fixJumps(ccContext ctx, size_t first, size_t last, size_t jmpStop, size_t jmpNext) {
	for (size_t i = first; i < last; i++) {
		jumpToFix jmp = getBuff(&ctx->jumps, i);
		switch (jmp->kind) {
			default :
				fatal(ERR_INTERNAL_ERROR"%t", jmp->node);
				return;

			case TOKEN_any:
				break;

			case OPER_all:
			case STMT_brk:
				fixJump(ctx->rt, jmp->offs, jmpStop, -1);
				break;

			case OPER_any:
			case STMT_con:
				fixJump(ctx->rt, jmp->offs, jmpNext, -1);
				break;
		}
		jmp->kind = TOKEN_any;
	}
	if (ctx->jumps.cnt == last) {
		ctx->jumps.cnt = first;
	}
}

/// Emit an instruction indexing nth element on stack.
static inline size_t emitStack(rtContext ctx, vmOpcode opc, ssize_t arg) {
	vmValue tmp = {0};
	tmp.u64 = ctx->vm.ss * vm_stk_align - arg;

	switch (opc) {
		default:
			fatal(ERR_INTERNAL_ERROR);
			return 0;

		case opc_drop:
		case opc_ldsp:
			if (tmp.u64 > ctx->vm.ss * vm_stk_align) {
				dbgTrace(ERR_INTERNAL_ERROR);
				return 0;
			}
			break;

		case opc_dup1:
		case opc_dup2:
		case opc_dup4:
		case opc_set1:
		case opc_set2:
		case opc_set4:
			tmp.u64 /= vm_stk_align;
			if (tmp.u64 > vm_regs) {
				dbgTrace(ERR_INTERNAL_ERROR);
				return 0;
			}
			break;
	}

	return emitOpc(ctx, opc, tmp);
}

/// Emit the address of the variable.
static inline size_t emitVarOffs(rtContext ctx, symn var) {
	if (!isStatic(var)) {
		return emitStack(ctx, opc_ldsp, var->offs);
	}
	return emitInt(ctx, opc_lref, var->offs);
}

/// Generate byte-code for OPER_all and OPER_any using jumps `a && b || c`.
static ccKind genCondition(ccContext ctx, astn ast) {
	if (ast == NULL || ast->type == NULL) {
		fatal(ERR_INTERNAL_ERROR);
		return CAST_any;
	}

	dbgCgen("%?s:%?u: `%t`: %T -> %K", ast->file, ast->line, ast, ast->type, CAST_bit);
	// generate instructions
	switch (ast->kind) {
		default:
			return genAst(ctx, ast, CAST_bit);

		case OPER_all:		// '&&'
		case OPER_any:		// '||'
			if (!genCondition(ctx, ast->op.lhso)) {
				dbgTraceAst(ast);
				return CAST_any;
			}

			vmOpcode opc = ast->kind != OPER_all ? opc_jnz : opc_jz;
			size_t jmpOffs = emit(ctx->rt, opc);
			if (jmpOffs == 0) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			addJump(ctx, jmpOffs, ast->kind, ast);

			if (!genCondition(ctx, ast->op.rhso)) {
				dbgTraceAst(ast);
				return CAST_any;
			}

			#ifdef DEBUGGING	// extra check: validate some conditions.
			dieif(ast->op.lhso->type != ctx->type_bol, ERR_INTERNAL_ERROR);
			dieif(ast->op.rhso->type != ctx->type_bol, ERR_INTERNAL_ERROR);
			#endif
			break;
	}
	return CAST_bit;
}
/// Generate byte-code from STMT_if.
static ccKind genBranch(ccContext ctx, astn ast) {
	rtContext rt = ctx->rt;
	if (ast->kind == STMT_sif && ast->stmt.init != NULL && ast->stmt.init->kind == TOKEN_val) {
		// the condition was evaluated by the parser, generate only the selected part
		astn part = bolValue(ast->stmt.init) ? ast->stmt.stmt : ast->stmt.step;
		if (part != NULL && !genAst(ctx, part, CAST_any)) {
			dbgTraceAst(ast);
			return CAST_any;
		}
		return CAST_vid;
	}
	if (ast->stmt.init && !genAst(ctx, ast->stmt.init, CAST_vid)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	struct astNode testValue;
	if (ast->kind == STMT_sif || (rt->foldConst && canFold(ctx))) {
		if (eval(ctx, &testValue, ast->stmt.test)) {
			// generate only 'then' or 'else' part according to the value of the condition
			astn part = bolValue(&testValue) ? ast->stmt.stmt : ast->stmt.step;
			// in case of 'static if', do not clean up local variables
			ccKind cast = ast->kind == STMT_sif ? CAST_any : CAST_vid;

			if (part != NULL && !genAst(ctx, part, cast)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			return CAST_vid;
		}
	}

	if (ast->kind == STMT_sif) {
		error(rt, ast->file, ast->line, ERR_INVALID_CONST_EXPR, ast->stmt.test);
		return CAST_any;
	}

	if (ast->stmt.stmt == NULL && ast->stmt.step == NULL) {
		// if (condition) {} else {}
		if (!genAst(ctx, ast->stmt.test, CAST_vid)) {
			dbgTraceAst(ast);
			return CAST_any;
		}
		warn(rt, ast->file, ast->line, WARN_EMPTY_STATEMENT, ast);
		return CAST_vid;
	}

	// generate condition, then and else branches if necessary
	size_t thisJumps = ctx->jumps.cnt;
	if (!genCondition(ctx, ast->stmt.test)) {
		dbgTraceAst(ast);
		return CAST_any;
	}
	size_t endJumps = ctx->jumps.cnt;

	size_t jmpTrue = emit(rt, opc_jz);
	if (jmpTrue <= 0) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	size_t stmtThen = emit(rt, markIP);
	if (ast->stmt.stmt && !genAst(ctx, ast->stmt.stmt, CAST_vid)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	size_t jmpFalse = 0;
	if (rt->vm.pc == jmpTrue) {
		// no then branch generated
		rollbackPc(rt);
		jmpFalse = emit(rt, opc_jnz);
		jmpTrue = 0;
	} else {
		jmpFalse = emit(rt, opc_jmp);
	}

	if (jmpFalse <= 0) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	size_t stmtElse = emit(rt, markIP);
	if (ast->stmt.step && !genAst(ctx, ast->stmt.step, CAST_vid)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	if (rt->vm.pc == jmpFalse) {
		// no else branch generated
		rollbackPc(rt);
		stmtElse = jmpFalse;
		jmpFalse = 0;
	}

	fixJump(rt, jmpTrue, stmtElse, -1);
	fixJump(rt, jmpFalse, emit(rt, markIP), -1);
	fixJumps(ctx, thisJumps, endJumps, stmtElse, stmtThen);
	return CAST_vid;
}
/// Generate byte-code from STMT_for.
static ccKind genLoop(ccContext ctx, astn ast) {
	rtContext rt = ctx->rt;
	size_t thisJumps = ctx->jumps.cnt;
	size_t spBegin = stkOffset(rt, 0);

	if (ast->stmt.init && !genAst(ctx, ast->stmt.init, CAST_vid)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	size_t jStep = emit(rt, opc_jmp);
	if (jStep <= 0) {		// continue;
		dbgTraceAst(ast);
		return CAST_any;
	}

	size_t lBody = emit(rt, markIP);
	if (ast->stmt.stmt && !genAst(ctx, ast->stmt.stmt, CAST_vid)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	size_t lCont = emit(rt, markIP);
	if (ast->stmt.step && !genAst(ctx, ast->stmt.step, CAST_vid)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	size_t lInc = emit(rt, markIP);
	fixJump(rt, jStep, emit(rt, markIP), -1);
	if (ast->stmt.test) {
		if (!genAst(ctx, ast->stmt.test, CAST_bit)) {
			dbgTraceAst(ast);
			return CAST_any;
		}
		if (!emitInt(rt, opc_jnz, lBody)) {		// continue;
			dbgTraceAst(ast);
			return CAST_any;
		}
	} else {
		if (!emitInt(rt, opc_jmp, lBody)) {		// continue;
			dbgTraceAst(ast);
			return CAST_any;
		}
	}

	size_t lBreak = emit(rt, markIP);
	addDbgStatement(rt, lCont, lInc, ast->stmt.step);
	addDbgStatement(rt, lInc, lBreak, ast->stmt.test);
	fixJumps(ctx, thisJumps, ctx->jumps.cnt, lBreak, lCont);

	// TODO: destroy local variables.
	if (!emitStack(rt, opc_drop, spBegin)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	return CAST_vid;
}

/// Generate byte-code for variable declaration with initialization.
/// Level of the invalid initialization: optional value assigned to a non-optional reference is an error if enabled.
static raiseLevel initRaiseLevel(ccContext ctx, symn variable, astn value) {
	if (variable->name != NULL && strcmp(variable->name, tag_name_result) == 0) {
		// TODO: the result of a function can not be declared optional: `return this.optional;`
		return raiseWInit;
	}
	if (ctx->errOptionalAssign && canAssign(ctx, variable, value, ATTR_mut)) {
		// only the optional check is failing: `int a& = null;`
		return raiseError;
	}
	return raiseWInit;
}

static ccKind genDeclaration(ccContext ctx, symn variable, ccKind get) {
	if (!isVariable(variable)) {
		// function, struct, alias or enum declaration.
		fatal(ERR_INTERNAL_ERROR);
		return CAST_vid;
	}

	if (variable->size == 0) {
		if (variable->type == NULL || variable->type->size == 0) {
			error(ctx->rt, variable->file, variable->line, ERR_EMIT_VARIABLE, variable);
			return CAST_vid;
		}
		if (variable->init == NULL || variable->init != ctx->init_und) {
			// not an undefined initializer: {...?}
			warn(ctx->rt, variable->file, variable->line, WARN_VARIABLE_TYPE_PARTIAL, variable);
		}
		variable->size = variable->type->size;
	}
	ccKind varCast = refCast(variable);
	if (get != CAST_vid) {
		logif(get != varCast, "%?s:%?u: %T(%K->%K)", variable->file, variable->line, variable, varCast, get);
	}

	rtContext rt = ctx->rt;
	astn varInit = variable->init;
	size_t varOffset = stkOffset(rt, variable->size);
	if (varInit == NULL) {
		varInit = variable->type->init;
		if (varInit != NULL) {
			debug(ctx->rt, variable->file, variable->line, WARN_USING_DEF_TYPE_INITIALIZER, variable, varInit);
		}
		else if (!isMutable(variable)) {
			error(rt, variable->file, variable->line, ERR_UNINITIALIZED_CONSTANT, variable);
		}
		else if (isInvokable(variable)) {
			error(rt, variable->file, variable->line, ERR_UNIMPLEMENTED_FUNCTION, variable);
		}
		else if (isFixedSizeArray(variable->type)) {
			warn(rt, variable->file, variable->line, ERR_UNINITIALIZED_ARRAY, variable);
		}
		else if (ctx->errUninitialized) {
			error(rt, variable->file, variable->line, ERR_UNINITIALIZED_VARIABLE, variable);
		}
		else {
			warn(rt, variable->file, variable->line, ERR_UNINITIALIZED_VARIABLE, variable);
		}
	}

	if (variable->offs == 0) {
		// local variable => on stack
		if (varInit == NULL || varInit->kind == STMT_beg) {
			if (!emitInt(rt, opc_spc, padOffset(variable->size, vm_stk_align))) {
				return CAST_any;
			}
			variable->offs = stkOffset(rt, 0);
		}
		if (varInit != NULL) {
			if (!canAssign(ctx, variable, varInit, ATTR_mut | ATTR_opt)) {
				raise(ctx->rt, initRaiseLevel(ctx, variable, varInit), varInit->file, varInit->line, ERR_INVALID_INITIALIZER, varInit);
			}
			if (!(varCast = genAst(ctx, varInit, varCast))) {
				dbgTraceAst(varInit);
				return CAST_any;
			}
			variable->offs = stkOffset(rt, 0);
		}
		dbgInfo("%?s:%?u: %.T is local(@%06x)", variable->file, variable->line, variable, variable->offs);
		if (varOffset != variable->offs) {
			dbgTrace(ERR_INTERNAL_ERROR);
			return CAST_any;
		}
	}
	else if (!isInline(variable)) {
		// global variable or function argument
		if (varInit != NULL) {
			if (!canAssign(ctx, variable, varInit, ATTR_mut | ATTR_opt)) {
				raise(ctx->rt, initRaiseLevel(ctx, variable, varInit), varInit->file, varInit->line, ERR_INVALID_INITIALIZER, varInit);
			}
			if (varCast != genAst(ctx, varInit, varCast)) {
				dbgTraceAst(varInit);
				return CAST_any;
			}
			if (varInit->kind != STMT_beg) {
				if (!emitVarOffs(rt, variable)) {
					return CAST_any;
				}
				if (!emitInt(rt, opc_sti, variable->size)) {
					return CAST_any;
				}
			}
		}
		if (isStatic(variable)) {
			dbgInfo("%?s:%?u: %.T is global(@%06x)", variable->file, variable->line, variable, variable->offs);
		} else {
			dbgInfo("%?s:%?u: %.T is param(@%06x)", variable->file, variable->line, variable, variable->offs);
		}
	}
	return varCast;
}

/// Size of an array element: fixed size arrays are stored inline, not by reference.
static inline size_t inlineSize(symn type) {
	if (isFixedSizeArray(type)) {
		return type->size;
	}
	return refSize(type);
}

/// Generate byte-code for variable indirect load.
static ccKind genIndirection(ccContext ctx, symn variable, ccKind get, int isIndex) {
	if (get == KIND_var) {
		// load only the offset of the variable, no matter if it's a reference or not
		// HACK: currently used to get the length of a slice
		return CAST_ptr;
	}

	rtContext rt = ctx->rt;
	symn type = variable->type;
	ccKind cast = refCast(variable);

	switch (variable->kind & MASK_kind) {
		default:
			fatal(ERR_INTERNAL_ERROR);
			return CAST_any;

		case KIND_typ:
		case KIND_fun:
			// typename is by reference, ex: pointer b = int32;
			if (!isIndex) {
				cast = CAST_any;
			}
			else if (isFixedSizeArray(variable)) {
				// element of a multidimensional array is stored inline, ex: `f[y]` in `float64 f[3][3]`
				cast = CAST_val;
			}
			type = variable;
			if (isIndex && isEnumType(type)) {
				// element of the values of an enumeration: `Enum[i]`
				type = type->type;
			}
			break;

		case KIND_var:
			if (isEnumType(type)) {
				type = type->type;
			}
			break;
	}

	if (get == CAST_arr && isVariable(variable) && isAssociativeArray(type)) {
		// a dictionary is a slice: reference to the values followed by the keys, and the length
		if (cast == CAST_ptr && !emitInt(rt, opc_ldi, vm_ref_size)) {
			return CAST_any;
		}
		if (!emitInt(rt, opc_ldi, 2 * vm_ref_size)) {
			return CAST_any;
		}
		return CAST_arr;
	}

	if (get == CAST_var && cast == CAST_arr && isVariable(variable) && isAssociativeArray(type)) {
		// variant of a dictionary: reference to the variable, the length is needed to find the keys
		return get;
	}

	if (get == CAST_ptr || get == CAST_obj || get == CAST_arr || get == CAST_var) {
		if (cast == get) {
			// make a copy of a reference, variant or slice
			if (!emitInt(rt, opc_ldi, refSize(variable))) {
				return CAST_any;
			}
			return get;
		}

		if (cast == CAST_ptr || cast == CAST_obj || cast == CAST_arr || cast == CAST_var) {
			// convert a variant or an array to a reference (ex: `int &a = var;`)
			if (!emitInt(rt, opc_ldi, vm_ref_size)) {
				return CAST_any;
			}
			return get;
		}

		// use the offset of the variable.
		return get;
	}

	if (cast == CAST_ptr || cast == CAST_obj) {
		// load reference indirection (variable is a reference to a value)
		if (!emitInt(rt, opc_ldi, vm_ref_size)) {
			return CAST_any;
		}
	}

	// load the value of the variable
	if (cast == CAST_u32) {
		int size = refSize(type);
		switch (size) {
			case 1:
				if (!emit(rt, opc_ldiu1)) {
					return CAST_any;
				}
				break;

			case 2:
				if (!emit(rt, opc_ldiu2)) {
					return CAST_any;
				}
				break;

			default:
				if (!emitInt(rt, opc_ldi, size)) {
					return CAST_any;
				}
				break;
		}
	}
	else if (isFixedSizeArray(type)) {
		// load the elements of the array, to be copied by value: `int a[3] = b;`
		if (!emitInt(rt, opc_ldi, type->size)) {
			return CAST_any;
		}
		return CAST_val;
	}
	else {
		if (!emitInt(rt, opc_ldi, refSize(type))) {
			return CAST_any;
		}
	}

	return castOf(type);
}
static ccKind genPreVarLen(ccContext ctx, astn ast, symn type, ccKind get, ccKind got) {
	rtContext rt = ctx->rt;

	// array: push length of variable first or copy.
	if (get == CAST_arr && got != CAST_arr && !isAssociativeArray(type)) {
		symn length = type->fields;
		if (length == NULL || !isStatic(length)) {
			error(rt, ast->file, ast->line, ERR_EMIT_LENGTH, NULL);
			return CAST_any;
		}
		if (!genVariable(ctx, length, refCast(length), ast)) {
			return CAST_any;
		}
	}

	// variant: push type of variable first or copy.
	if (get == CAST_var && got != CAST_var) {
		if (!emitVarOffs(rt, type)) {
			return CAST_any;
		}
	}
	return get;
}

/// Save and reset the offset of a symbol generated only for the evaluation.
static int evalSave(ccContext ctx, symn sym) {
	struct evalContextRec *eval = ctx->eval;
	if (eval->savedCount >= maxEvalSymbols) {
		error(ctx->rt, sym->file, sym->line, ERR_EMIT_VARIABLE, sym);
		return 0;
	}
	eval->saved[eval->savedCount].sym = sym;
	eval->saved[eval->savedCount].offs = sym->offs;
	eval->saved[eval->savedCount].size = sym->size;
	eval->savedCount += 1;
	sym->offs = 0;
	return 1;
}

/// Generate the pure function invoked by the evaluated expression.
static int evalFunction(ccContext ctx, symn fun) {
	struct evalContextRec *eval = ctx->eval;
	rtContext rt = ctx->rt;

	if (!isPure(fun) || fun->init == NULL) {
		// can be referenced, but the evaluation stops if it is invoked
		return 1;
	}
	// the variable can not be initialized with the address of the function generated for the evaluation
	int invoked = eval->variable == NULL || eval->callee == fun;
	for (int i = 0; i < eval->savedCount; i++) {
		if (eval->saved[i].sym == fun) {
			// already generated, or recursive call
			return invoked;
		}
	}
	if (!invoked) {
		// referenced only, the evaluation stops if it is invoked
		return 1;
	}
	if (!evalSave(ctx, fun)) {
		return 0;
	}

	// place the function inside the expression, and jump over it
	int silenced = ctx->silenced;
	const char *file = ctx->file;
	int line = ctx->line;
	size_t stack = stkOffset(rt, 0);
	size_t jmp = emit(rt, opc_jmp);
	eval->callee = NULL;
	if (jmp == 0 || !genFunction(ctx, fun)) {
		return 0;
	}
	fixJump(rt, jmp, emit(rt, markIP), stack);
	// the warnings are reported when the function is generated
	ctx->silenced = silenced;
	// keep the location of the statement invoking the function, see: raise
	ctx->file = file;
	ctx->line = line;
	return 1;
}

/// Check if the pure function being generated can use the symbol: `int sqr!(int x) { return x * x; }`.
static int isPureUsage(ccContext ctx, symn sym) {
	switch (sym->kind & MASK_kind) {
		default:
			// types and inline expressions, the expanded expression is verified
			return 1;

		case KIND_fun:
			// pure functions and the builtin raise: `assert(x > 0)`
			return isPure(sym) || sym == ctx->libc_dbg;

		case KIND_var:
			if (!isStatic(sym)) {
				// parameters and local variables
				return 1;
			}
			if (isMutable(sym)) {
				// static variables, native functions which are not pure
				return sym == ctx->libc_dbg;
			}
			if (isInvokable(sym)) {
				// forward declared pure functions, pure native functions
				return 1;
			}
			// constants initialized at compile time
			return sym->offs != 0 && sym->offs < ctx->constEnd;
	}
}

/// Generate byte-code for variable usage.
static ccKind genVariable(ccContext ctx, symn variable, ccKind get, astn ast) {
	rtContext rt = ctx->rt;
	symn type = variable->type;
	ccKind got = refCast(variable);

	dbgCgen("%?s:%?u: `%T`: %K -> %K", ast->file, ast->line, variable, variable->kind, get);
	if (variable == ctx->null_ref) {
		switch (get) {
			default:
				dbgTraceAst(ast);
				return CAST_any;

			case CAST_var:
				// variant a = null;
				if (!emitVarOffs(rt, type)) {
					return CAST_any;
				}
				break;

			case CAST_arr:
				// int a[] = null;
				if (!emitOffs(rt, 0)) {
					return CAST_any;
				}
				break;

			case CAST_ptr:
			case CAST_obj:
				// pointer a = null;
				break;
		}
		if (!emitInt(rt, opc_lref, 0)) {	//push reference
			return CAST_any;
		}
		return get;
	}

	symn owner = ctx->owner;
	if (owner != NULL && ctx->eval == NULL && isFunction(owner) && isPure(owner) && !isPureUsage(ctx, variable)) {
		error(rt, ast->file, ast->line, ERR_NOT_PURE_FUNCTION, owner, variable);
	}

	switch (variable->kind & MASK_kind) {
		default:
			fatal(ERR_INTERNAL_ERROR);
			return CAST_any;

		case KIND_def:
			if (ctx->eval != NULL && ctx->eval->callee == variable) {
				// alias of the invoked function
				ctx->eval->callee = linkOf(variable->init, 1);
			}
			// generate inline
			return genAst(ctx, variable->init, get);

		case KIND_typ:
			if (get == CAST_arr && isEnumType(variable)) {
				// an enumeration is an array of its values: `int values[] = Enum;`
				// or a dictionary, the names are stored after the values: `int values[string] = Enum;`
				symn values = enumValues(variable);
				if (values != NULL) {
					return genVariable(ctx, values, get, ast);
				}
			}
			// typename is by reference
			got = CAST_ptr;
			break;

		case KIND_fun:
			if (ctx->eval != NULL && !evalFunction(ctx, variable)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			// typename is by reference
			got = CAST_ptr;
			break;

		case KIND_var:
			if (ctx->eval != NULL && isStatic(variable) && isPure(variable) && isInvokable(variable)) {
				// forward declared pure function: use its implementation
				symn function = linkOf(variable->init, 0);
				if (function != NULL && isFunction(function) && isPure(function)) {
					if (ctx->eval->callee == variable) {
						ctx->eval->callee = function;
					}
					return genVariable(ctx, function, get, ast);
				}
			}
			break;
	}

	if (variable->offs == 0) {
		error(rt, ast->file, ast->line, ERR_EMIT_VARIABLE, variable);
	}

	if (!genPreVarLen(ctx, ast, type, get, got)) {
		return CAST_any;
	}

	// generate the address of the variable
	if (!emitVarOffs(rt, variable)) {
		return CAST_any;
	}

	return genIndirection(ctx, variable, get, 0);
}
/// Generate byte-code for OPER_dot `a.b`.
static ccKind genMember(ccContext ctx, astn ast, ccKind get) {
	rtContext rt = ctx->rt;
	symn object = linkOf(ast->op.lhso, 1);
	symn member = linkOf(ast->op.rhso, 1);

	dbgCgen("%?s:%?u: %t", ast->file, ast->line, ast);
	if (member == NULL && ast->op.rhso != NULL) {
		astn call = ast->op.rhso;
		if (call->kind == OPER_fnc) {
			member = linkOf(call->op.lhso, 1);
		}
	}
	if (object == NULL && ast->op.lhso != NULL) {
		// we may have an expression that is not a variable: a[0].x;
		object = ast->op.lhso->type;
	}

	if (!object || !member) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	if (isStatic(member)) {
		if (isVariable(object) && !isArrayType(object->type)) {
			warn(rt, ast->file, ast->line, WARN_STATIC_FIELD_ACCESS, member, object->type);
		}
		return genAst(ctx, ast->op.rhso, get);
	}

	if (isTypeExpr(ast->op.lhso)) {
		// check what is on the left side
		error(rt, ast->file, ast->line, ERR_INVALID_FIELD_ACCESS, member);
		return CAST_any;
	}

	if (!genPreVarLen(ctx, ast, member->type, get, refCast(member))) {
		return CAST_any;
	}

	// HACK: dynamic array length: do not load indirect the address of the first element
	ccKind lhsCast = member == ctx->length_ref || (member->owner != NULL && isAssociativeArray(member->owner)) ? KIND_var : CAST_ptr;
	if (!genAst(ctx, ast->op.lhso, lhsCast)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	if (!emitInt(rt, opc_inc, member->offs)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	return genIndirection(ctx, member, get, 0);
}
/// Generate byte-code for OPER_idx `a[b]`.
static ccKind genIndex(ccContext ctx, astn ast, ccKind get) {
	rtContext rt = ctx->rt;
	struct astNode tmp = {0};

	if (!genPreVarLen(ctx, ast, ast->type, get, refCast(ast->type))) {
		return CAST_any;
	}

	dbgCgen("%?s:%?u: %t", ast->file, ast->line, ast);
	symn array = ast->op.lhso->type;

	int checkBounds = 0;
	if (rt->checkBounds) {
		// unknown size arrays (`int a[*]`) have no length to check against
		checkBounds = isFixedSizeArray(array) || isDynamicSizeArray(array);
	}

	size_t elementSize = inlineSize(ast->type);	// size of array element
	if (rt->foldConst && canFold(ctx) && eval(ctx, &tmp, ast->op.rhso) == CAST_i64) {
		int64_t index = intValue(&tmp);
		if (checkBounds && index < 0) {
			error(rt, ast->file, ast->line, ERR_INVALID_ARRAY_INDEX, ast);
			return CAST_any;
		}
		if (isFixedSizeArray(array)) {
			struct astNode len = {0};
			if (eval(ctx, &len, array->fields->init) == CAST_i64) {
				if (index >= intValue(&len)) {
					error(rt, ast->file, ast->line, ERR_INVALID_ARRAY_INDEX, ast);
					return CAST_any;
				}
				// index is verified at compile time
				checkBounds = 0;
			}
		}
		if (!checkBounds) {
			if (!genAst(ctx, ast->op.lhso, CAST_ptr)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			if (!emitInt(rt, opc_inc, elementSize * index)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			return genIndirection(ctx, ast->type, get, 1);
		}
	}

	// checked access loads the length with the reference: […, length, reference, index
	if (!genAst(ctx, ast->op.lhso, checkBounds ? CAST_arr : CAST_ptr)) {
		dbgTraceAst(ast);
		return CAST_any;
	}
	if (!genAst(ctx, ast->op.rhso, refCast(ctx->type_int))) {
		dbgTraceAst(ast);
		return CAST_any;
	}
	if (!emitInt(rt, checkBounds ? opc_ckdx : opc_mad, elementSize)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	return genIndirection(ctx, ast->type, get, 1);
}
/// Generate byte-code for OPER_idx `a[...end]` and `a[start ... end]`.
static ccKind genSlice(ccContext ctx, astn ast) {
	rtContext rt = ctx->rt;
	struct astNode tmp = {0};

	if (ast->op.rhso == NULL || ast->op.rhso->kind != PNCT_dot3) {
		return CAST_any;
	}

	astn start = ast->op.rhso->op.lhso;	// optional: `a[...end]` slices from the first element
	astn end = ast->op.rhso->op.rhso;

	symn array = ast->op.lhso->type;
	size_t elementSize = inlineSize(array->type);	// size of array element
	// unknown size arrays (`int a[*]`) have no length to check against
	int checkBounds = isFixedSizeArray(array) || isDynamicSizeArray(array);

	int64_t startValue = 0;
	int constStart = start == NULL;
	if (start != NULL && rt->foldConst && canFold(ctx) && eval(ctx, &tmp, start) == CAST_i64) {
		startValue = intValue(&tmp);
		constStart = 1;
		if (startValue < 0) {
			error(rt, ast->file, ast->line, ERR_INVALID_ARRAY_INDEX, ast);
			return CAST_any;
		}
	}

	if (constStart && rt->foldConst && canFold(ctx) && eval(ctx, &tmp, end) == CAST_i64) {
		int64_t endValue = intValue(&tmp);
		if (endValue < startValue) {
			error(rt, ast->file, ast->line, ERR_INVALID_ARRAY_INDEX, ast);
			return CAST_any;
		}
		if (isFixedSizeArray(array)) {
			struct astNode len = {0};
			if (eval(ctx, &len, array->fields->init) == CAST_i64) {
				if (endValue > intValue(&len)) {
					error(rt, ast->file, ast->line, ERR_INVALID_ARRAY_INDEX, ast);
					return CAST_any;
				}
				// range is verified at compile time
				checkBounds = 0;
			}
		}
		if (!checkBounds) {
			// emit the constant length and the offset reference
			if (!emitOffs(rt, endValue - startValue)) {
				return CAST_any;
			}
			if (!genAst(ctx, ast->op.lhso, CAST_ptr)) {
				return CAST_any;
			}
			if (startValue > 0 && !emitInt(rt, opc_inc, startValue * elementSize)) {
				return CAST_any;
			}
			return CAST_arr;
		}
	}

	if (start == NULL) {
		// `a[...end]`: stack: […, count, length, reference
		if (!genAst(ctx, end, refCast(ctx->type_int))) {
			return CAST_any;
		}
		if (!genAst(ctx, ast->op.lhso, checkBounds ? CAST_arr : CAST_ptr)) {
			return CAST_any;
		}
		if (checkBounds && !emit(rt, opc_cklen)) {
			return CAST_any;
		}
		return CAST_arr;
	}

	// `a[start ... end]`: stack: […, start, end, length, reference
	if (!genAst(ctx, start, refCast(ctx->type_int))) {
		return CAST_any;
	}
	if (!genAst(ctx, end, refCast(ctx->type_int))) {
		return CAST_any;
	}
	if (checkBounds) {
		if (!genAst(ctx, ast->op.lhso, CAST_arr)) {
			return CAST_any;
		}
		// trap if end is greater than the length of the array
		if (!emit(rt, opc_cklen)) {
			return CAST_any;
		}
	}
	else if (!genAst(ctx, ast->op.lhso, CAST_ptr)) {
		return CAST_any;
	}

	// stack: […, start, end, reference: compute the reference of the first element
	if (!emitInt(rt, opc_dup1, 2)) {
		return CAST_any;
	}
	if (!emitInt(rt, opc_mad, elementSize)) {
		return CAST_any;
	}

	// compute the length of the slice: end - start, overflows if start is greater than end
	if (!emitInt(rt, opc_dup1, 1)) {
		return CAST_any;
	}
	if (!emitInt(rt, opc_dup1, 3)) {
		return CAST_any;
	}
	if (!emit(rt, i32_sub)) {
		return CAST_any;
	}
	if (!emitInt(rt, opc_set1, 3)) {
		return CAST_any;
	}

	// stack: […, count, end, reference: trap if count overflowed (start was greater than end)
	if (!emit(rt, opc_cklen)) {
		return CAST_any;
	}

	return CAST_arr;
}

/// Generate byte-code for OPER_fnc `a(b)`.
static ccKind genEmit(ccContext ctx, astn ast, ccKind get) {
	rtContext rt = ctx->rt;
	symn function = linkOf(ast->op.lhso, 0);
	if (function == NULL || function != ctx->emit_opc) {
		error(rt, ast->file, ast->line, ERR_INVALID_CAST, ast);
		dbgTraceAst(ast);
		return CAST_any;
	}

	// emit intrinsic
	astn args = chainArgs(ast->op.rhso);
	const size_t locals = stkOffset(rt, 0);
	dbgCgen("%?s:%?u: emit: %t", ast->file, ast->line, ast);
	// Reverse Polish notation: int32 c = emit(int32(a), int32(b), i32.add);
	for (astn arg = args; arg != NULL; arg = arg->next) {
		dbgCgen("%?s:%?u: emit.arg: %t", args->file, args->line, args);
		if (!genAst(ctx, arg, CAST_any)) {
			dbgTraceAst(args);
			return CAST_any;
		}
		// extra check to not underflow the stack
		if (stkOffset(rt, 0) < locals) {
			error(rt, ast->file, ast->line, ERR_EMIT_STATEMENT, ast);
		}

		if (arg->kind == OPER_fnc && arg->op.lhso != NULL) {
			symn lnk = linkOf(arg->op.lhso, 1);
			if (lnk != NULL && lnk == arg->type) {
				// old type cast: pointer(value)
				continue;
			}
			if (lnk != NULL && isTypeCast(lnk)) {
				// new type cast: int32(value)
				continue;
			}
		}

		symn lnk = linkOf(arg, 1);
		if (lnk != NULL && lnk->init && lnk->init->kind == TOKEN_opc) {
			// instruction: add.i32
			continue;
		}

		if (ast->file == NULL && ast->line == 0) {
			// generated emit, do not warn
			continue;
		}
		if (lnk != NULL && arg == args && arg->next == NULL) {
			// single argument emit: emit(v), do not warn
			continue;
		}
		raise(rt, raiseWEmit, ast->file, ast->line, WARN_PASS_ARG_NO_CAST, arg, arg->type);
	}
	return get;
}

// TODO: simplify
/// Get the first statement to be executed, following the selected branch of the static if statements.
static astn firstStatement(astn stmt) {
	for (; stmt != NULL; stmt = stmt->next) {
		astn part;
		if (stmt->kind == STMT_beg) {
			part = stmt->stmt.stmt;
		}
		else if (stmt->kind == STMT_sif && stmt->stmt.init != NULL && stmt->stmt.init->kind == TOKEN_val) {
			part = bolValue(stmt->stmt.init) ? stmt->stmt.stmt : stmt->stmt.step;
		}
		else {
			return stmt;
		}
		astn first = firstStatement(part);
		if (first != NULL) {
			return first;
		}
	}
	return NULL;
}

/// Get the expression returned by the first statement of the function, if the invocation can be expanded:
/// `int sqr(int x) { return x * x; }`
/// `float sin(float x) { static if (preferNativeCalls) { return sin.native(x); } ... }`
static astn inlineExpr(ccContext ctx, symn function) {
	rtContext rt = ctx->rt;
	if (!rt->foldInline || ctx->eval != NULL) {
		// compile time evaluation invokes only pure functions
		return NULL;
	}
	if (!isFunction(function) || function->init == NULL || function->init->kind != STMT_beg) {
		return NULL;
	}
	if (function->params == NULL || refCast(function->params) != refCast(function->params->type)) {
		return NULL;
	}
	if (ctx->owner != NULL && isFunction(ctx->owner)) {
		if (function == ctx->owner) {
			// recursive function
			return NULL;
		}
		if (isPure(ctx->owner) && !isPure(function)) {
			// the error is raised by the invocation
			return NULL;
		}
	}
	astn stmt = firstStatement(function->init);
	if (stmt == NULL || stmt->kind != STMT_ret) {
		return NULL;
	}
	if (stmt->ret.value == NULL || stmt->ret.value->kind != ASGN_set) {
		return NULL;
	}

	astn value = stmt->ret.value->op.rhso;
	if (value == NULL || value->kind == STMT_beg) {
		// literal initializer: `return {x: 1, y: 2};`
		return NULL;
	}
	return value;
}

static ccKind genCallArgs(ccContext ctx, astn ast, ccKind get) {
	rtContext rt = ctx->rt;
	symn function = linkOf(ast->op.lhso, 0);
	if (function != NULL && isTypename(function)) {
		// cast the result of the emit to type: int32(emit(value))
		astn arg = ast->op.rhso;
		if (arg != NULL && arg->kind == OPER_fnc) {
			if (linkOf(arg->op.lhso, 0) == ctx->emit_opc) {
				size_t offs = stkOffset(rt, padOffset(function->size, vm_stk_align));
				ccKind result = genEmit(ctx, ast->op.rhso, get);
				if (offs != stkOffset(rt, 0)) {
					error(rt, ast->file, ast->line, ERR_INVALID_CAST, ast);
				}
				return result;
			}
		}
	}

	if (ast->op.lhso && ast->op.lhso->kind == RECORD_kwd) {
		dieif(function != ctx->type_rec, ERR_INTERNAL_ERROR);
		if (!emitVarOffs(rt, ast->op.rhso->type)) {
			dbgTraceAst(ast);
			return CAST_any;
		}
		return castOf(ctx->type_rec);
	}

	if (ast->op.lhso && ast->op.lhso->kind == INLINE_kwd) {
		dieif (function != ctx->emit_opc, ERR_INTERNAL_ERROR);
		return genEmit(ctx, ast, get);
	}
	if (function == ctx->type_vid) {
		return genAst(ctx, ast->op.rhso, CAST_vid);
	}

	if (function == ctx->type_var || function == ctx->type_ptr) {
		astn arg = ast->op.rhso;
		// casts may have a single argument
		if (arg == NULL || arg->kind == OPER_com) {
			error(rt, ast->file, ast->line, ERR_INVALID_CAST, ast);
			return CAST_any;
		}

		ccKind cast = refCast(function);
		return genAst(ctx, arg, cast);
	}

	if (function == NULL || function->params == NULL) {
		error(rt, ast->file, ast->line, ERR_EMIT_STATEMENT, ast);
		dbgTraceAst(ast);
		return CAST_any;
	}

	struct astNode extraFile = {0};
	struct astNode extraLine = {0};
	struct astNode extraResult = {0};
	symn vaElemType = NULL;
	astn vaList = NULL;

	// bind the arguments to the parameters
	if (function->params != NULL) {
		// add extra (file, line, ...) arguments to the raise builtin function
		astn arg = chainArgs(ast->op.rhso);
		symn prm = function->params;
		int argc = 0;

		if (function == ctx->libc_dbg) {
			const char *file = ast->file;
			int line = ast->line;

			// use the location of the expression statement, not the expansion
			if (ctx->file != NULL && ctx->line > 0) {
				file = ctx->file;
				line = ctx->line;
				dbgCgen("%?s:%?u: Using the location of the last expression statement", file, line);
			}

			// add two extra computed arguments to the raise function(file and line)
			extraFile.kind = TOKEN_val;
			extraLine.kind = TOKEN_val;
			extraFile.type = function->params->next->type;
			extraLine.type = function->params->next->next->type;
			extraFile.id.name = file;
			extraLine.cInt = line;

			// chain the new arguments
			extraFile.next = &extraLine;
			extraLine.next = arg;
			arg = &extraFile;
		}

		if (function->params->init != NULL) {
			extraResult = *function->params->init;
		}

		extraResult.type = function->params->type;
		extraResult.next = arg;
		arg = &extraResult;

		while (prm != NULL) {
			if (argc >= maxTokenCount) {
				error(rt, ast->file, ast->line, ERR_EXPR_TOO_COMPLEX, ast);
				dbgTraceAst(ast);
				return CAST_any;
			}
			if (arg != NULL && arg->kind == OPER_adr && (isIndirect(prm) || isMutable(prm))) {
				// drop `&`: the argument is passed by reference (validated by the type checker)
				arg->op.rhso->next = arg->next;
				prm->init = arg->op.rhso;
			} else {
				prm->init = arg;
			}
			argc += 1;

			// advance
			if (isVariadic(prm) && (arg == NULL || arg->kind != PNCT_dot3)) {
				vaElemType = prm->type->type;
				vaList = arg;
				arg = NULL;
			}
			prm = prm->next;
			if (arg == NULL) {
				break;
			}
			arg = arg->next;
		}

		// more or less args than params is a fatal error
		// should have been raised by the type checker
		if (prm != NULL || arg != NULL) {
			fatal(ERR_INTERNAL_ERROR);
			return CAST_any;
		}
	}

	const ccKind resultCast = refCast(function->params->type);
	const size_t resultOffs = stkOffset(rt, function->params->size);
	// values of a function enumeration are called by reference, not expanded: `Easing.quad(t)`
	// functions returning an expression are expanded: `int sqr(int x) { return x * x; }`
	const astn inlined = inlineExpr(ctx, function);
	const int expand = inlined != NULL || (isInline(function) && function->params != enumSignature(function->type));
	struct {
		struct symNode var;
		struct astNode ast;
	} tempArguments[8], *temp = tempArguments;

	// constant passed by reference, try to fold the call: `int32(Month.January)`
	if (rt->foldConst && canFold(ctx) && (ctx->eval == NULL || ctx->eval->ast != ast)) {
		for (symn prm = function->params->next; prm != NULL; prm = prm->next) {
			if (!isIndirect(prm) || isIndirect(prm->type) || isVariadic(prm)) {
				continue;
			}
			if (prm->init == NULL || !isInlineValue(prm->init)) {
				continue;
			}
			struct astNode value;
			switch (eval(ctx, &value, ast)) {
				default:
					break;

				case CAST_bit:
				case CAST_i64:
				case CAST_f64:
					return genAst(ctx, &value, resultCast);
			}
			break;
		}
	}

	// first make an array of varargs
	ssize_t vaLength = 0;
	if (vaElemType != NULL) {
		size_t vaStore = 0;
		if (vaElemType->size % vm_stk_align != 0) {
			vaStore = vaElemType->size;

			size_t vaAlloc = 0;
			for (astn arg = vaList; arg; arg = arg->next) {
				vaAlloc += vaStore;
			}

			vaAlloc = padOffset(vaAlloc, vm_stk_align);
			if (!emitInt(rt, opc_spc, vaAlloc)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
		}
		else {
			// reverse the list of arguments: stack works in reverse order
			astn reverse = NULL;
			for (astn arg = vaList; arg; ) {
				astn next = arg->next;
				arg->next = reverse;
				reverse = arg;
				arg = next;
			}
			vaList = reverse;
		}

		// generate the arguments
		size_t vaOffset = stkOffset(rt, 0);
		for (astn arg = vaList; arg; arg = arg->next) {
			if (!genAst(ctx, arg, refCast(vaElemType))) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			if (vaStore != 0) {
				if (!emitStack(rt, opc_ldsp, vaOffset)) {
					dbgTraceAst(ast);
					return CAST_any;
				}
				if (!emitInt(rt, opc_sti, vaStore)) {
					dbgTraceAst(ast);
					return CAST_any;
				}
				vaOffset -= vaStore;
			}
			vaLength += 1;
		}
	}

	// convert const ref parameter arguments to local variables
	for (symn prm = function->params; prm; prm = prm->next) {
		astn arg = prm->init;

		if (isVariadic(prm) && (arg == NULL || arg->kind != PNCT_dot3)) {
			size_t vaOffset = stkOffset(rt, 0);
			if (!emitOffs(rt, vaLength)) {
				return CAST_any;
			}
			if (!emitStack(rt, opc_ldsp, vaOffset)) {
				return CAST_any;
			}

			if (temp >= tempArguments + lengthOf(tempArguments)) {
				fatal(ERR_INTERNAL_ERROR);
				return CAST_any;
			}
			memset(temp, 0, sizeof(*temp));
			temp->var.name = "<.va_arg>";
			temp->var.kind = KIND_var;
			temp->var.type = prm->type;
			updateReference(&temp->var);
			temp->var.init = prm->init;
			temp->var.offs = stkOffset(rt, 0);
			temp->var.size = prm->size;
			temp->var.unit = prm->unit;
			temp->var.file = prm->file;
			temp->var.line = prm->line;

			temp->ast.kind = TOKEN_var;
			temp->ast.type = prm->type;
			temp->ast.id.link = &temp->var;
			temp->ast.id.name = prm->name;
			temp->ast.id.hash = 0;
			temp->ast.id.used = NULL;
			prm->init = &temp->ast;
			temp++;
			break;
		}

		if (!isIndirect(prm)) {
			continue;
		}
		ccKind typCast = refCast(prm->type);
		if (typCast == CAST_ptr || typCast == CAST_obj) {
			continue;
		}

		dieif(arg == NULL, ERR_INTERNAL_ERROR);
		switch (arg->kind) {

			default:
				break;

			case TOKEN_var:
			case OPER_dot:
				if (isInlineValue(arg)) {
					// alias of a constant: `Enum.value`, `inline c = 3;`
					break;
				}
				// fall through

			case OPER_idx:
			case OPER_adr:
			case PNCT_dot3:
				// if argument is already a variable, do not create a new one
				continue;

			case TOKEN_any:
			case TOKEN_val:
				// no need to extract "string constants" to variable
				if (isIndirect(arg->type)) {
					continue;
				}
				break;
		}

		debug(rt, ast->file, ast->line, WARN_ADDING_TEMPORARY_VAR, prm, arg);
		if (temp >= tempArguments + lengthOf(tempArguments)) {
			fatal(ERR_INTERNAL_ERROR);
			return CAST_any;
		}

		memset(temp, 0, sizeof(*temp));
		temp->var.kind = symbolKind(KIND_var | typCast);
		temp->var.type = prm->type;
		updateReference(&temp->var);
		temp->var.init = prm->init;
		temp->var.offs = 0;
		temp->var.size = prm->type->size;
		temp->var.unit = prm->unit;
		temp->var.file = prm->file;
		temp->var.line = prm->line;

		temp->ast.kind = TOKEN_var;
		temp->ast.type = prm->type;
		temp->ast.id.link = &temp->var;
		temp->ast.id.name = prm->name;
		temp->ast.id.hash = 0;
		temp->ast.id.used = NULL;

		ccKind got = genDeclaration(ctx, &temp->var, CAST_vid);
		if (got == CAST_any) {
			if (ctx->eval == NULL) {
				fatal(ERR_INTERNAL_ERROR);
			}
			return CAST_any;
		}

		prm->init = &temp->ast;
		temp++;
	}

	// generate arguments (push or cache)
	const size_t locals = stkOffset(rt, 0);
	size_t resultPos = stkOffset(rt, function->params->size);
	if (preAllocateArgs && isFunction(function)) {
		size_t preAlloc = argsSize(function);
		// alloc space for result and arguments
		if (preAlloc > 0 && !emitInt(rt, opc_spc, preAlloc)) {
			dbgTraceAst(ast);
			return CAST_any;
		}
	}

	// generate arguments
	size_t offs = 0;
	for (symn prm = function->params; prm; prm = prm->next) {

		// skip generating void parameter
		if (prm->size == 0) {
			continue;
		}

		// the result of the expanded function is the value of the expression
		if (inlined != NULL && prm == function->params) {
			continue;
		}

		// update offset of inline variable
		if (isInline(prm)) {
			prm->offs = locals + offs;
			continue;
		}

		astn arg = prm->init;
		if (arg && arg->kind == PNCT_dot3 && isVariadic(prm)) {
			// drop `...`
			arg = arg->op.rhso;
		}

		// A read-only expanded expression can use a stack variable directly,
		// avoiding a temporary argument and result copy.
		if (expand && inlined != NULL && isReadOnlyExpr(inlined) && arg != NULL && arg->kind == TOKEN_var) {
			symn variable = arg->id.link;
			if (variable != NULL && isVariable(variable) && !isStatic(variable) && !isInline(variable) &&
				variable->offs != 0 &&
				variable->type == prm->type && variable->size == prm->size) {
				prm->offs = variable->offs;
				continue;
			}
		}

		// allocate space for uninitialized arguments
		if (arg == NULL || arg->kind == TOKEN_any) {
			if (prm->name && *prm->name == '.') {
				debug(rt, ast->file, ast->line, ERR_UNINITIALIZED_VARIABLE, prm);
			}
			else if (ctx->errUninitialized) {
				error(rt, ast->file, ast->line, ERR_UNINITIALIZED_VARIABLE, prm);
			}
			else {
				warn(rt, ast->file, ast->line, ERR_UNINITIALIZED_VARIABLE, prm);
			}
			if (!emitInt(rt, opc_spc, prm->size)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			continue;
		}

		// generate value
		offs += padOffset(prm->size, vm_stk_align);

		// generate the argument value
		dbgCgen("%?s:%?u: %K: `%T` -> %K", ast->file, ast->line, kindOf(prm), prm, refCast(prm));
		size_t argOffs = stkOffset(rt, prm->size);
		if (!genAst(ctx, arg, refCast(prm))) {
			dbgTraceAst(ast);
			return CAST_any;
		}

		if (argOffs != stkOffset(rt, 0)) {
			logif(ERR_INTERNAL_ERROR, "argument size does not match parameter size");
			dbgTraceAst(ast);
			return CAST_any;
		}

		// move the argument to its pre-allocated position; the offset is not relative while the function is expanded
		if (preAllocateArgs && !expand && argOffs - locals > prm->offs) {
			if (!emitStack(rt, opc_ldsp, locals + prm->offs)) {
				dbgTrace(ERR_INTERNAL_ERROR);
				return CAST_any;
			}
			if (!emitInt(rt, opc_sti, prm->size)) {
				dbgTrace(ERR_INTERNAL_ERROR);
				return CAST_any;
			}
		}

		if (expand) {
			prm->offs = locals + offs;
		}
	}

	if (expand) {
		// generate inline expression
		astn body = function->init;
		astn value = body;
		if (inlined != NULL) {
			// recursive invocations are not expanded: the function has no body while it is expanded
			function->init = NULL;
			value = inlined;
		}
		ccKind got = genAst(ctx, value, resultCast);
		function->init = body;
		if (!got) {
			dbgTraceAst(value);
			return CAST_any;
		}
		resultPos = stkOffset(rt, 0);
	}
	else {
		if (ctx->eval != NULL) {
			// the function is invoked, not only referenced
			ctx->eval->callee = linkOf(ast->op.lhso, 1);
		}
		if (!genAst(ctx, ast->op.lhso, CAST_ptr)) {
			dbgTraceAst(ast);
			return CAST_any;
		}
		if (ctx->eval != NULL) {
			ctx->eval->callee = NULL;
		}
		if (!emit(rt, opc_call)) {
			dbgTraceAst(ast);
			return CAST_any;
		}
	}

	if (resultPos != resultOffs && function->params->size > 0) {
		// move result value and free some temporary locals

		size_t assignBegin = emit(rt, markIP);
		// move result value and free some temporary locals
		if (!emitStack(rt, opc_ldsp, resultPos)) {
			dbgTrace(ERR_INTERNAL_ERROR);
			return CAST_any;
		}
		if (!emitInt(rt, opc_ldi, function->params->size)) {
			dbgTrace(ERR_INTERNAL_ERROR);
			return CAST_any;
		}
		size_t assignEnd = emit(rt, markIP);
		if (!emitStack(rt, opc_ldsp, resultOffs)) {
			dbgTrace(ERR_INTERNAL_ERROR);
			return CAST_any;
		}
		if (!emitInt(rt, opc_sti, function->params->size)) {
			dbgTrace(ERR_INTERNAL_ERROR);
			return CAST_any;
		}

		// optimize generated assignment to a single `set` instruction
		if (foldAssignment(rt, assignBegin, assignEnd)) {
			dbgInfo("assignment optimized: %t", ast);
		}
	}

	// drop cached arguments, except result.
	if (!emitStack(rt, opc_drop, resultOffs)) {
		fatal(ERR_INTERNAL_ERROR);
		return CAST_any;
	}

	return resultCast;
}
/// Generate byte-code for OPER_fnc `a(b)`.
static ccKind genCall(ccContext ctx, astn ast, ccKind get) {
	symn function = linkOf(ast->op.lhso, 0);
	symn params = function != NULL ? function->params : NULL;
	size_t offsets[maxTokenCount];
	astn values[maxTokenCount];
	int argc = 0;

	// save parameter offsets and init value
	for (symn prm = params; prm != NULL; prm = prm->next) {
		if (argc >= maxTokenCount) {
			error(ctx->rt, ast->file, ast->line, ERR_EXPR_TOO_COMPLEX, ast);
			dbgTraceAst(ast);
			return CAST_any;
		}
		offsets[argc] = prm->offs;
		values[argc] = prm->init;
		argc += 1;
	}

	ccKind result = genCallArgs(ctx, ast, get);

	// restore parameter offsets and reset init value, even if the arguments were not generated
	argc = 0;
	for (symn prm = params; prm != NULL; prm = prm->next) {
		prm->offs = offsets[argc];
		prm->init = values[argc];
		argc += 1;
	}
	return result;
}

/// Emit operator based on type: (add, sub, mul, ...)
// TODO: this should be implemented using operator overloading in `lang.cmpl`
static ccKind genOperator(rtContext ctx, ccToken token, ccKind cast) {
	vmOpcode opc = opc_last;
	switch (token) {
		default:
			// opc = opc_last;
			break;

		case OPER_not:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_bit:
					opc = opc_not;
					break;
			}
			break;

		case OPER_ceq:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_ptr:
				case CAST_obj:
					opc = vmSelect(i32_ceq, i64_ceq);
					break;

				case CAST_bit:
				case CAST_i32:
				case CAST_u32:
					opc = i32_ceq;
					break;

				case CAST_i64:
				case CAST_u64:
					opc = i64_ceq;
					break;

				case CAST_f32:
					opc = f32_ceq;
					break;

				case CAST_f64:
					opc = f64_ceq;
					break;
			}
			break;

		case OPER_cne:
			if (!genOperator(ctx, OPER_ceq, cast)) {
				dbgTrace(ERR_INTERNAL_ERROR);
				return CAST_any;
			}
			opc = opc_not;
			break;

		case OPER_clt:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_bit:
				case CAST_i32:
					opc = i32_clt;
					break;

				case CAST_i64:
					opc = i64_clt;
					break;

				case CAST_u32:
					opc = u32_clt;
					break;

				case CAST_u64:
					opc = u64_clt;
					break;

				case CAST_f32:
					opc = f32_clt;
					break;

				case CAST_f64:
					opc = f64_clt;
					break;
			}
			break;

		case OPER_cle:
			if (cast == CAST_f64) {
				if (!emitInt(ctx, opc_dup4, 0)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, f64_clt)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_dup4, 1)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, f64_ceq)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, u32_ior)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_set1, 4)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_drop, 12)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				opc = opc_nop;
				break;
			}
			if (cast == CAST_f32) {
				if (!emitInt(ctx, opc_dup2, 0)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, f32_clt)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_dup2, 1)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, f32_ceq)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, u32_ior)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_set1, 2)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_drop, 4)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				opc = opc_nop;
				break;
			}

			if (!genOperator(ctx, OPER_cgt, cast)) {
				dbgTrace(ERR_INTERNAL_ERROR);
				return CAST_any;
			}
			opc = opc_not;
			break;

		case OPER_cgt:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_bit:
				case CAST_i32:
					opc = i32_cgt;
					break;

				case CAST_i64:
					opc = i64_cgt;
					break;

				case CAST_u32:
					opc = u32_cgt;
					break;

				case CAST_u64:
					opc = u64_cgt;
					break;

				case CAST_f32:
					opc = f32_cgt;
					break;

				case CAST_f64:
					opc = f64_cgt;
					break;
			}
			break;

		case OPER_cge:
			if (cast == CAST_f64) {
				if (!emitInt(ctx, opc_dup4, 0)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, f64_cgt)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_dup4, 1)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, f64_ceq)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, u32_ior)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_set1, 4)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_drop, 12)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				opc = opc_nop;
				break;
			}
			if (cast == CAST_f32) {
				if (!emitInt(ctx, opc_dup2, 0)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, f32_cgt)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_dup2, 1)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, f32_ceq)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emit(ctx, u32_ior)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_set1, 2)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				if (!emitInt(ctx, opc_drop, 4)) {
					dbgTrace(ERR_INTERNAL_ERROR);
					return CAST_any;
				}
				opc = opc_nop;
				break;
			}
			if (!genOperator(ctx, OPER_clt, cast)) {
				dbgTrace(ERR_INTERNAL_ERROR);
				return CAST_any;
			}
			opc = opc_not;
			break;

		case OPER_mns:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_i32:
				case CAST_u32:
					opc = i32_neg;
					break;

				case CAST_i64:
				case CAST_u64:
					opc = i64_neg;
					break;

				case CAST_f32:
					opc = f32_neg;
					break;

				case CAST_f64:
					opc = f64_neg;
					break;
			}
			break;

		case OPER_add:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_i32:
				case CAST_u32:
					opc = i32_add;
					break;

				case CAST_i64:
				case CAST_u64:
					opc = i64_add;
					break;

				case CAST_f32:
					opc = f32_add;
					break;

				case CAST_f64:
					opc = f64_add;
					break;
			}
			break;

		case OPER_sub:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_i32:
				case CAST_u32:
					opc = i32_sub;
					break;

				case CAST_i64:
				case CAST_u64:
					opc = i64_sub;
					break;

				case CAST_f32:
					opc = f32_sub;
					break;

				case CAST_f64:
					opc = f64_sub;
					break;
			}
			break;

		case OPER_mul:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_i32:
					opc = i32_mul;
					break;

				case CAST_i64:
					opc = i64_mul;
					break;

				case CAST_u32:
					opc = u32_mul;
					break;

				case CAST_u64:
					opc = u64_mul;
					break;

				case CAST_f32:
					opc = f32_mul;
					break;

				case CAST_f64:
					opc = f64_mul;
					break;
			}
			break;

		case OPER_div:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_i32:
					opc = i32_div;
					break;

				case CAST_i64:
					opc = i64_div;
					break;

				case CAST_u32:
					opc = u32_div;
					break;

				case CAST_u64:
					opc = u64_div;
					break;

				case CAST_f32:
					opc = f32_div;
					break;

				case CAST_f64:
					opc = f64_div;
					break;
			}
			break;

		case OPER_mod:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_i32:
					opc = i32_rem;
					break;

				case CAST_i64:
					opc = i64_rem;
					break;

				case CAST_u32:
					opc = u32_rem;
					break;

				case CAST_u64:
					opc = u64_rem;
					break;

				case CAST_f32:
					opc = f32_rem;
					break;

				case CAST_f64:
					opc = f64_rem;
					break;
			}
			break;

		case OPER_cmt:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_i32:
				case CAST_u32:
					opc = u32_cmt;
					break;

				case CAST_i64:
				case CAST_u64:
					opc = u64_cmt;
					break;
			}
			break;

		case OPER_shl:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_i32:
				case CAST_u32:
					opc = u32_shl;
					break;

				case CAST_i64:
				case CAST_u64:
					opc = u64_shl;
					break;
			}
			break;

		case OPER_shr:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_i32:
					opc = u32_sar;
					break;

				case CAST_i64:
					opc = u64_sar;
					break;

				case CAST_u32:
					opc = u32_shr;
					break;

				case CAST_u64:
					opc = u64_shr;
					break;
			}
			break;

		case OPER_and:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_bit:
				case CAST_i32:
				case CAST_u32:
					opc = u32_and;
					break;

				case CAST_i64:
				case CAST_u64:
					opc = u64_and;
					break;
			}
			break;

		case OPER_ior:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_bit:
				case CAST_i32:
				case CAST_u32:
					opc = u32_ior;
					break;

				case CAST_i64:
				case CAST_u64:
					opc = u64_ior;
					break;
			}
			break;

		case OPER_xor:
			switch (cast) {
				default:
					return CAST_any;

				case CAST_bit:
				case CAST_u32:
				case CAST_i32:
					opc = u32_xor;
					break;

				case CAST_i64:
				case CAST_u64:
					opc = u64_xor;
					break;
			}
			break;
	}

	if (opc != opc_nop && !emit(ctx, opc)) {
		return CAST_any;
	}

	return cast;
}

/// Generate byte-code for OPER_sel `a ? b : c`.
static ccKind genLogical(ccContext ctx, astn ast) {
	rtContext rt = ctx->rt;
	struct astNode tmp;

	dieif(ast->op.rhso == NULL || ast->op.rhso->kind != OPER_cln, ERR_INTERNAL_ERROR);
	if (rt->foldConst && canFold(ctx) && eval(ctx, &tmp, ast->op.lhso) == CAST_bit) {
		if (!genAst(ctx, bolValue(&tmp) ? ast->op.rhso->op.lhso : ast->op.rhso->op.rhso, CAST_any)) {
			dbgTraceAst(ast);
			return CAST_any;
		}
		return refCast(ast->type);
	}

	size_t spBegin = stkOffset(rt, 0);
	if (!genAst(ctx, ast->op.lhso, CAST_bit)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	size_t jmpTrue = emit(rt, opc_jz);
	if (jmpTrue == 0) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	if (!genAst(ctx, ast->op.rhso->op.lhso, CAST_any)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	size_t jmpFalse = emit(rt, opc_jmp);
	if (jmpFalse == 0) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	fixJump(rt, jmpTrue, emit(rt, markIP), spBegin);
	if (!genAst(ctx, ast->op.rhso->op.rhso, CAST_any)) {
		dbgTraceAst(ast);
		return CAST_any;
	}

	fixJump(rt, jmpFalse, emit(rt, markIP), -1);
	return refCast(ast->type);
}

/// Generate bytecode from abstract syntax tree.
static ccKind genAst(ccContext ctx, astn ast, ccKind get) {
	rtContext rt = ctx->rt;

	if (ast == NULL || ast->type == NULL) {
		if (ctx->eval == NULL) {
			fatal(ERR_INTERNAL_ERROR);
		}
		return CAST_any;
	}

	const size_t ipBegin = emit(rt, markIP);
	const size_t spBegin = stkOffset(rt, 0);
	const size_t spEnd = stkOffset(rt, refCast(ast->type));
	ccKind op, got = refCast(ast->type);

	if (get == CAST_any) {
		get = got;
	}

	dbgCgen("%?s:%?u: `%t`: %T -> %K", ast->file, ast->line, ast, ast->type, get);
	// generate instructions
	switch (ast->kind) {
		default:
			fatal(ERR_INTERNAL_ERROR);
			return CAST_any;

		case STMT_beg:
			// statement block or function body or initializer
			for (astn ptr = ast->stmt.stmt; ptr != NULL; ptr = ptr->next) {
				int errors = rt->errors;
				int nested = ptr->kind == STMT_beg;
				size_t ipStart2 = emit(rt, markIP);
				ctx->file = ptr->file;
				ctx->line = ptr->line;
				if (!genAst(ctx, ptr, nested ? get : CAST_any)) {
					if (errors == rt->errors) {
						// report unreported error
						error(rt, ptr->file, ptr->line, ERR_EMIT_STATEMENT, ptr);
					}
					return CAST_any;
				}
				addDbgStatement(rt, ipStart2, emit(rt, markIP), ptr);
			}
			if (get == CAST_vid) {
				// clean the stack: remove local variables
				got = CAST_val;
			}
			if (get == CAST_val) {
				// {...}: may produce local variables
				got = CAST_val;
			}
			break;

		case STMT_end:
			// expression statement
			// save the position for inline calls
			ctx->file = ast->file;
			ctx->line = ast->line;
			if (!genAst(ctx, ast->stmt.stmt, CAST_vid)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			dieif(spBegin != stkOffset(rt, 0), ERR_INTERNAL_ERROR);
			break;

		case STMT_for:
			if (!(got = genLoop(ctx, ast))) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			dieif(get != CAST_vid, ERR_INTERNAL_ERROR);
			break;

		case STMT_if:
		case STMT_sif:
			if (!(got = genBranch(ctx, ast))) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			dieif(get != CAST_vid, ERR_INTERNAL_ERROR);
			break;

		case STMT_con:
		case STMT_brk:
			dieif(get != CAST_vid, ERR_INTERNAL_ERROR);

			size_t stBreak = stkOffset(rt, 0);
			for (symn s = ast->jmp.scope; s != NULL; s = s->scope) {
				if (s->nest <= ast->jmp.nest) {
					break;
				}
				if (!isVariable(s) || isStatic(s)) {
					continue;
				}

				stBreak -= padOffset(s->size, vm_stk_align);
				dbgCgen("todo.destroy: %T", s);
			}

			// drop cached arguments, except result.
			if (!emitStack(rt, opc_drop, stBreak)) {
				fatal(ERR_INTERNAL_ERROR);
				return CAST_any;
			}

			size_t ifJmp = emit(rt, opc_jmp);
			if (ifJmp == 0) {
				dbgTraceAst(ast);
				return CAST_any;
			}

			fixJump(rt, 0, 0, spBegin);
			addJump(ctx, ifJmp, ast->kind, ast);
			break;

		case STMT_ret:
			dieif(get != CAST_vid, ERR_INTERNAL_ERROR);
			if (ast->ret.value != NULL) {
				astn res = ast->ret.value;
				// `return 3;` must be modified to `return (result := 3);`
				dieif(res->kind != ASGN_set, ERR_INTERNAL_ERROR);

				if (res->type == ctx->type_vid && res->kind == ASGN_set) {
					// do not generate assignment to void(ie: `void f1() { return f2(); }`)
					res = res->op.rhso;
				}
				if (!genAst(ctx, res, CAST_vid)) {
					dbgTraceAst(ast);
					return CAST_any;
				}
			}
			// TODO: destroy local variables.
			if (!emitStack(rt, opc_drop, vm_ref_size + argsSize(ast->ret.func))) {
				dbgTrace(ERR_INTERNAL_ERROR);
				return CAST_any;
			}
			if (!emit(rt, opc_jmpi)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			fixJump(rt, 0, 0, spBegin);
			break;

		case OPER_fnc:		// '()'
			// parenthesised expression: `(value)`
			if (ast->op.lhso == NULL) {
				if (!(got = genAst(ctx, ast->op.rhso, get))) {
					dbgTraceAst(ast);
					return CAST_any;
				}
				break;
			}

			// compile-time evaluated expression: `static(value)`
			if (ast->op.lhso->kind == STATIC_kwd) {
				struct astNode value;
				switch (eval(ctx, &value, ast->op.rhso)) {
					default:
						if (ctx->eval == NULL) {
							error(rt, ast->file, ast->line, ERR_INVALID_CONST_EXPR, ast->op.rhso);
						}
						dbgTraceAst(ast);
						return CAST_any;

					case CAST_bit:
					case CAST_i64:
					case CAST_f64:
						break;
				}
				if (!(got = genAst(ctx, &value, get))) {
					dbgTraceAst(ast);
					return CAST_any;
				}
				break;
			}

			// function call: `function(arguments)`
			if (!(got = genCall(ctx, ast, get))) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			if (got == CAST_ptr && get != CAST_ptr && get != CAST_obj && get != CAST_vid && ast->type != NULL && isTypename(ast->type)) {
				ccKind cast = refCast(ast->type);
				if (cast != CAST_ptr && cast != CAST_obj && cast != CAST_arr && cast != CAST_var && cast != CAST_vid) {
					// the call returns a reference to the value: `mat4f value = variant.as(data, mat4f);`
					if (!emitInt(rt, opc_ldi, ast->type->size)) {
						dbgTraceAst(ast);
						return CAST_any;
					}
					got = cast;
				}
			}
			break;

		case OPER_idx:      // '[]'
			if (ast->op.rhso && ast->op.rhso->kind == PNCT_dot3) {
				// make a slice: a[ ... 3]
				if (!(got = genSlice(ctx, ast))) {
					dbgTraceAst(ast);
					return CAST_any;
				}
				break;
			}
			if (!(got = genIndex(ctx, ast, get))) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			break;

		case OPER_dot:      // '.'
			if (!(got = genMember(ctx, ast, get))) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			break;

		case OPER_adr:		// '&'
		case PNCT_dot3:		// '...'
			// `&` and `...` may be used only in arguments, raise error if used somewhere else
			error(rt, ast->file, ast->line, ERR_INVALID_OPERATOR, ast, ctx->type_ptr, ast->type);
			// fall through

		case OPER_pls:		// '+'
			if (!(got = genAst(ctx, ast->op.rhso, get))) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			break;

		case OPER_not:		// '!'
		case OPER_mns:		// '-'
		case OPER_cmt:		// '~'
			if (!genAst(ctx, ast->op.rhso, got)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			if (!genOperator(rt, ast->kind, got)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			break;

		case OPER_shl:		// '>>'
		case OPER_shr:		// '<<'
		case OPER_and:		// '&'
		case OPER_ior:		// '|'
		case OPER_xor:		// '^'

		case OPER_ceq:		// '=='
		case OPER_cne:		// '!='
		case OPER_clt:		// '<'
		case OPER_cle:		// '<='
		case OPER_cgt:		// '>'
		case OPER_cge:		// '>='

		case OPER_add:		// '+'
		case OPER_sub:		// '-'
		case OPER_mul:		// '*'
		case OPER_div:		// '/'
		case OPER_mod:		// '%'
			if (!(op = genAst(ctx, ast->op.lhso, CAST_any))) {    // (int == int): bool
				dbgTraceAst(ast);
				return CAST_any;
			}
			if (!genAst(ctx, ast->op.rhso, CAST_any)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			if (!genOperator(rt, ast->kind, op)) {    // uint % int => u32.mod
				dbgTraceAst(ast);
				return CAST_any;
			}

			#ifdef DEBUGGING	// extra check: validate some conditions.
			switch (ast->kind) {
				default:
					if (ast->op.lhso->type != ast->op.rhso->type) {
						fatal(ERR_INTERNAL_ERROR);
						break;
					}
					break;

				case OPER_shl:
				case OPER_shr:
					dieif(ast->type != ast->op.lhso->type, ERR_INTERNAL_ERROR);
					dieif(ast->op.rhso->type != ctx->type_i32, ERR_INTERNAL_ERROR);
					break;
			}
			switch (ast->kind) {
				default:
					break;

				case OPER_ceq:
				case OPER_cne:
				case OPER_clt:
				case OPER_cle:
				case OPER_cgt:
				case OPER_cge:
					dieif(got != CAST_bit, ERR_INTERNAL_ERROR": (%t) -> %K", ast, got);
			}
			#endif
			break;

		case OPER_all:		// '&&'
		case OPER_any:		// '||'
			if (!genAst(ctx, ast->op.lhso, CAST_bit)) {
				dbgTraceAst(ast);
				return CAST_any;
			}

			// duplicate lhs and check if it is true
			if (!emitInt(rt, opc_dup1, 0)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			vmOpcode opc = ast->kind != OPER_all ? opc_jnz : opc_jz;
			size_t jmp = emit(rt, opc);
			if (jmp == 0) {
				dbgTraceAst(ast);
				return CAST_any;
			}

			// discard lhs and replace it with rhs
			if (!emitInt(rt, opc_spc, -vm_stk_align)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			if (!genAst(ctx, ast->op.rhso, CAST_bit)) {
				dbgTraceAst(ast);
				return CAST_any;
			}

			fixJump(rt, jmp, emit(rt, markIP), spEnd);

			#ifdef DEBUGGING	// extra check: validate some conditions.
			dieif(ast->op.lhso->type != ctx->type_bol, ERR_INTERNAL_ERROR);
			dieif(ast->op.rhso->type != ctx->type_bol, ERR_INTERNAL_ERROR);
			dieif(got != CAST_bit, ERR_INTERNAL_ERROR": (%t) -> %K", ast, got);
			#endif
			break;

		case OPER_sel:      // '?:'
			if (!genLogical(ctx, ast)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			break;

		case INIT_set:  	// '='
		case ASGN_set: {	// '='
			ccKind cast = refCast(ast->op.lhso->type);
			size_t size = refSize(ast->op.lhso->type);
			if (isFixedSizeArray(ast->op.lhso->type)) {
				// the elements of the array are copied by value: `a = b;`
				size = ast->op.lhso->type->size;
				cast = CAST_val;
				got = CAST_val;
			}
			dieif(size == 0, ERR_INTERNAL_ERROR);

			symn var = linkOf(ast->op.lhso, 0);
			if (ast->kind == INIT_set) {
				// initialize variables by reference as reference
				if (var != NULL && isIndirect(var)) {
					size = vm_ref_size;
					cast = CAST_ptr;
				}
			}

			if (var != NULL && isVariable(var) && !isStatic(var)) {
				if (!canAssign(ctx, var, ast->op.rhso, ATTR_mut | ATTR_opt)) {
					raise(ctx->rt, initRaiseLevel(ctx, var, ast->op.rhso), ast->file, ast->line, ERR_INVALID_INITIALIZER, ast);
				}
				else if (ast->kind != INIT_set && !isMutable(var)) {
					raise(ctx->rt, raiseWInit, ast->file, ast->line, ERR_INVALID_CONST_ASSIGN, ast);
				}
			}
			if (!genAst(ctx, ast->op.rhso, cast)) {
				dbgTraceAst(ast);
				return CAST_any;
			}

			if (ast->type == ctx->emit_opc && spBegin != stkOffset(rt, -padOffset(size, vm_stk_align))) {
				// raise an error if the size of the variable is not the same as the emitted size: `int32 var = emit(int64(0));`
				error(rt, ast->op.rhso->file, ast->op.rhso->line, ERR_INVALID_EMIT_SIZE, ast, size, stkOffset(rt, -spBegin));
			}

			if (get != CAST_vid) {
				// in case a = b = sum(2, 700);
				// duplicate the result
				if (!emitInt(rt, opc_ldsp, 0)) {
					dbgTraceAst(ast);
					return CAST_any;
				}
				if (!emitInt(rt, opc_ldi, size)) {
					dbgTraceAst(ast);
					return CAST_any;
				}
			}

			switch (cast) {
				default:
					cast = CAST_ptr;
					break;

				case CAST_ptr:
					size = ctx->type_ptr->size;
					cast = KIND_var;
					break;

				case CAST_obj:
					size = ctx->type_obj->size;
					cast = KIND_var;
					break;

				case CAST_arr:
				case CAST_var:
					// assign arrays and variants
					size = ctx->type_var->size;
					cast = KIND_var;
					break;
			}

			if (!genAst(ctx, ast->op.lhso, cast)) {
				dbgTraceAst(ast);
				return CAST_any;
			}
			size_t codeEnd = emitInt(rt, opc_sti, size);
			if (!codeEnd) {
				dbgTraceAst(ast);
				return CAST_any;
			}

			// optimize assignments.
			if (rt->foldAssign && foldAssignment(rt, ipBegin, codeEnd)) {
				if (get == CAST_vid && stkOffset(rt, 0) < spBegin) {
					// we probably cleared the stack
					got = CAST_vid;
				}
			}
			break;
		}

		case TOKEN_opc:
			if (!emitInt(rt, ast->opc.code, ast->opc.args)) {
				return CAST_any;
			}
			if (ast->opc.code == opc_nfc) {
				// in case of native call the result is what was requested: emit(float32(3), float32.sin)
				// float32.sin is not a reference, the native call is invoked and a value returned
				got = get;
			}
			break;

		case TOKEN_val:
			if (get == CAST_vid) {
				// void("message") || void(0)
				debug(rt, ast->file, ast->line, WARN_NO_CODE_GENERATED, ast);
				return CAST_vid;
			}
			switch (got) {
				default:
					fatal(ERR_INTERNAL_ERROR);
					return CAST_any;

				case CAST_bit:
				case CAST_i32:
				case CAST_u32:
				case CAST_i64:
				case CAST_u64:
					if (!emitI64(rt, ast->cInt)) {
						dbgTraceAst(ast);
						return CAST_any;
					}
					got = CAST_i64;
					break;

				case CAST_f32:
				case CAST_f64:
					if (!emitF64(rt, ast->cFlt)) {
						dbgTraceAst(ast);
						return CAST_any;
					}
					got = CAST_f64;
					break;

				case CAST_ptr:
				case CAST_obj:
				case CAST_arr: // push reference
					if (get == CAST_var && !emitOffs(rt, ast->type->offs)) {
						dbgTraceAst(ast);
						return CAST_any;
					}
					if (get == CAST_arr && !emitOffs(rt, strlen(ast->id.name))) {
						dbgTraceAst(ast);
						return CAST_any;
					}
					if (!emitRef(rt, vmOffset(rt, ast->id.name))) {
						dbgTraceAst(ast);
						return CAST_any;
					}
					if (get == CAST_arr) {
						got = CAST_arr;
					}
					else {
						got = CAST_ptr;
					}
					break;
			}
			break;

		case TOKEN_var: {                // var, func, type, enum, alias
			symn var = ast->id.link;
			if (ctx->eval != NULL && isTypename(var) && !isStatic(var)) {
				// the declaration of the record is not finished, its size is not known: `struct T { static assert(sizeof(T) > 0); }`
				return CAST_any;
			}
			dieif(isTypename(var) && !isStatic(var), ERR_INTERNAL_ERROR);	// types are static
			dieif(isFunction(var) && !isStatic(var), ERR_INTERNAL_ERROR);	// functions are static

			if (var->tag == ast) {
				if (isStatic(var) || isInline(var)) {
					// static variables are already generated.
					dbgInfo("%?s:%?u: not a variable declaration: %T", ast->file, ast->line, var);
				}
				else if (ctx->eval != NULL && !evalSave(ctx, var)) {
					// the variable is local to the function generated for the evaluation
					dbgTraceAst(ast);
					return CAST_any;
				}
				else if (!(got = genDeclaration(ctx, var, get))) {
					dbgTraceAst(ast);
					return CAST_any;
				}
				// TODO: type definition returns CAST_vid
				get = got;
			}
			else {
				if (ast->type == ctx->emit_opc) {
					// TODO: find a better solution
					get = KIND_var;
				}
				if (!(got = genVariable(ctx, var, get, ast))) {
					dbgTraceAst(ast);
					return CAST_any;
				}
			}
			break;
		}
	}

	if (get == KIND_var && (got == CAST_ptr || got == CAST_obj || got == CAST_arr)) {
		get = got;
	}

	// generate cast
	if (get != got) {
		if ((get == CAST_u32 || get == CAST_u64) && (got == CAST_f32 || got == CAST_f64)) {
			raise(rt, raiseWSign, ctx->file, ctx->line, WARN_USING_SIGNED_CAST, ast);
		}
		if ((get == CAST_f32 || get == CAST_f64) && (got == CAST_u32 || got == CAST_u64)) {
			raise(rt, raiseWSign, ctx->file, ctx->line, WARN_USING_SIGNED_CAST, ast);
		}

		vmOpcode cast = opc_last;
		switch (get) {
			default:
				break;

			case CAST_vid:
				// TODO: destroy local variables.
				if (!emitStack(rt, opc_drop, spBegin)) {
					dbgTraceAst(ast);
					return CAST_any;
				}
				cast = opc_nop;
				break;

			case CAST_bit:
				switch (got) {
					default:
						break;

					case CAST_u32:
					case CAST_i32:
						cast = i32_bol;
						break;

					case CAST_i64:
					case CAST_u64:
						cast = i64_bol;
						break;

					case CAST_f32:
						cast = f32_bol;
						break;

					case CAST_f64:
						cast = f64_bol;
						break;
				}
				break;

			case CAST_i32:
			case CAST_u32:
				switch (got) {
					default:
						break;

					case CAST_bit:
					case CAST_i32:
					case CAST_u32:
						cast = opc_nop;
						break;

					case CAST_i64:
					case CAST_u64:
						cast = i64_i32;
						break;

					case CAST_f32:
						cast = f32_i32;
						break;

					case CAST_f64:
						cast = f64_i32;
						break;
				}
				break;

			case CAST_u64:
			case CAST_i64:
				switch (got) {
					default:
						break;

					case CAST_bit:
					case CAST_i32:
						cast = i32_i64;
						break;

					case CAST_u32:
						cast = u32_i64;
						break;

					case CAST_i64:
					case CAST_u64:
						cast = opc_nop;
						break;

					case CAST_f32:
						cast = f32_i64;
						break;

					case CAST_f64:
						cast = f64_i64;
						break;
				}
				break;

			case CAST_f32:
				switch (got) {
					default:
						break;

					case CAST_bit:
					case CAST_i32:
					case CAST_u32:
						cast = i32_f32;
						break;

					case CAST_i64:
					case CAST_u64:
						cast = i64_f32;
						break;

					case CAST_f64:
						cast = f64_f32;
						break;
				}
				break;

			case CAST_f64:
				switch (got) {
					default:
						break;

					case CAST_bit:
					case CAST_i32:
					case CAST_u32:
						cast = i32_f64;
						break;

					case CAST_i64:
					case CAST_u64:
						cast = i64_f64;
						break;

					case CAST_f32:
						cast = f32_f64;
						break;
				}
				break;

			case CAST_ptr:
			case CAST_obj:
				switch (got) {
					default:
						break;
					case CAST_ptr:
					case CAST_obj:
						cast = opc_nop;
						break;
				}
				break;
		}

		if (cast == opc_last || (cast != opc_nop && !emit(rt, cast))) {
			error(rt, ast->file, ast->line, ERR_CAST_EXPRESSION, ast, got, get);
			return CAST_any;
		}

		got = get;
	}

	return got;
}

/// Generate the bytecode of a function.
static int genFunction(ccContext ctx, symn fun) {
	rtContext rt = ctx->rt;
	size_t jumps = ctx->jumps.cnt;
	size_t offs = 0;
	// recalculate the offsets of the parameters
	for (symn param = fun->params; param != NULL; param = param->next) {
		if (isStatic(param)) {
			fatal(ERR_INTERNAL_ERROR);
			return 0;
		}
		if (param->size == 0) {
			param->size = padOffset(param->type->size, vm_stk_align);
		}
		param->offs = offs += param->size;
	}

	// function starts here
	fun->offs = emit(rt, markIP);
	size_t dbgStmt = rt->dbg ? rt->dbg->statements.cnt : 0;

	// reset the stack size and max jump
	fixJump(rt, 0, fun->offs, vm_ref_size + argsSize(fun));

	// the body of a pure function can use only pure functions and constants, see: isPureUsage
	symn owner = ctx->owner;
	ctx->owner = fun;
	int generated = genAst(ctx, fun->init, CAST_vid) != CAST_any;
	ctx->owner = owner;
	if (!generated) {
		error(rt, fun->file, fun->line, ERR_EMIT_FUNCTION, fun);
#ifdef DEBUGGING
		size_t end = emit(rt, markIP);
		for (size_t n = fun->offs; n <= end; ) {
			unsigned char *ip = nextOpc(rt, &n, NULL);
			if (ip == NULL) {
				// invalid offset
				break;
			}
			size_t pc = vmOffset(rt, ip);
			printFmt(stdout, NULL, "%06x  %.9A\n", pc, ip);
		}
#endif
		return 0;
	}

	if (stkOffset(rt, 0) != vm_ref_size + argsSize(fun)) {
		error(rt, fun->file, fun->line, ERR_EMIT_FUNCTION, fun);
		return 0;
	}

	// mark the end of the generated function body
	size_t endBody = emit(rt, markIP);

	// remove the last (drop; ret) instructions if possible
	if (testOcp(rt, rt->vm.pc, opc_spc, NULL)) {
		size_t pc = fun->offs;
		for (size_t i = pc; i < rt->vm.pc; ) {
			pc = i;
			if (!nextOpc(rt, &i, NULL)) {
				fatal(ERR_INTERNAL_ERROR);
				return 0;
			}
		}
		if (rt->vm.px < pc && testOcp(rt, pc, opc_jmpi, NULL)) {
			// it is safe to remove the last opcode (clear stack)
			if (rollbackPc(rt)) {
				rt->vm.pc = pc;
			}
		}
	}
	// last instruction of a function must be: ret
	if (!testOcp(rt, rt->vm.pc, opc_jmpi, NULL)) {
		if (fun->params->type != ctx->type_vid) {
			error(rt, fun->file, fun->line, ERR_EMIT_FUNCTION_NO_RET, fun);
			return 0;
		}
		if (!emit(rt, opc_jmpi)) {
			error(rt, fun->file, fun->line, ERR_EMIT_FUNCTION, fun);
			return 0;
		}
	}
	if (ctx->jumps.cnt > jumps) {
		jumpToFix jmp = getBuff(&ctx->jumps, jumps);
		fatal(ERR_INTERNAL_ERROR": invalid jump: `%t`", jmp->node);
	}
	fun->size = emit(rt, markIP) - fun->offs;
	fun->kind |= ATTR_stat;

	if (rt->dbg != NULL) {
		size_t end = emit(rt, markIP);
		// no debug statement generated for this symbol, probably is an empty function
		// or an extra return was generated at the end of a void function.
		if (dbgStmt == rt->dbg->statements.cnt || endBody < end) {
			addDbgStatement(rt, fun->offs, end, fun->tag);
		}
		for (size_t i = dbgStmt; i < rt->dbg->statements.cnt; i++) {
			dbgn dbg = getBuff(&rt->dbg->statements, i);
			dbg->fun = fun;
		}
	}

	return 1;
}

/// Stop the evaluation: the expression is not a constant.
static inline vmError evalStop(struct evalContextRec *eval, vmError error) {
	eval->error = error;
	return error;
}

/// Check that the accessed memory is inside the given region.
static inline int evalInside(size_t offs, size_t size, size_t begin, size_t end) {
	return offs >= begin && offs <= end && size <= end - offs;
}

/// Monitor the execution of the expression, stop if it does something that is not constant.
static vmError evalMonitor(dbgContext dbg, vmError error, size_t pc, size_t ss, void *sp, int mode) {
	struct evalContextRec *eval = (struct evalContextRec *) dbg;
	rtContext rt = dbg->rt;
	(void) ss;

	if (error != noError) {
		if (error == divisionByZero && mode == 0) {
			// floating point division by zero is not an error
			return noError;
		}
		return evalStop(eval, error);
	}
	if (eval->base == NULL) {
		// first call: the stack is empty
		eval->base = sp;
	}
	if (mode != 0) {
		// enter or leave a function
		return noError;
	}

	const size_t stackMin = rt->_end - rt->_mem;
	const size_t stackTop = (unsigned char *) sp - rt->_mem;
	const size_t stackEnd = (unsigned char *) eval->base - rt->_mem;
	if (stackTop < stackMin || stackTop > stackEnd || pc < eval->begin || pc > eval->halt) {
		return evalStop(eval, illegalState);
	}
	if (++eval->steps > maxEvalSteps) {
		// probably an endless loop or recursion
		return evalStop(eval, illegalState);
	}

	const size_t live = (stackEnd - stackTop) / vm_stk_align;
	const vmInstruction ip = vmPointer(rt, pc);
	const int32_t *stack = sp;

	if (pc == eval->halt) {
		// the expression is evaluated, stop before halt is invoked
		if (live != eval->resultSize) {
			return evalStop(eval, illegalState);
		}
		memcpy(&eval->result, sp, live * vm_stk_align);
		eval->done = 1;
		return illegalState;
	}

	// the instruction can use only the values pushed by the expression
	size_t need = opcode_tbl[ip->opc].stack_in;
	switch (ip->opc) {
		default:
			break;

		case opc_nfc: {
			libc last = (libc) rt->cc->native->data;
			libc nfc = NULL;
			if (ip->rel > 0 && (size_t) ip->rel <= last->offs) {
				nfc = ((libc *) rt->vm.nfc)[ip->rel];
			}
			if (nfc == NULL || nfc->sym == NULL) {
				return evalStop(eval, illegalInstruction);
			}
			if (!isPure(nfc->sym) && !(rt->cc->evalStatement && nfc->sym == rt->cc->libc_dbg)) {
				// only the statements executed at compile time can raise: `static assert(...)`
				return evalStop(eval, illegalInstruction);
			}
			need = nfc->in;
			break;
		}

		case opc_spc:
			if (ip->rel < 0) {
				need = -ip->rel / vm_stk_align;
				break;
			}
			if ((size_t) ip->rel > stackTop - stackMin) {
				return evalStop(eval, stackOverflow);
			}
			// uninitialized variables are zero, to have the same result each time
			memset((unsigned char *) sp - ip->rel, 0, ip->rel);
			break;

		case opc_ldsp:
			// only the address of a value pushed by the expression is the same each time
			// the end of the pushed values is the address of an empty array: `raise(level, trace, message)`
			need = (ip->rel + vm_stk_align - 1) / vm_stk_align;
			break;

		case opc_dup1:
		case opc_set1:
			need = ip->idx + 1;
			break;

		case opc_dup2:
		case opc_set2:
			need = ip->idx + 2;
			break;

		case opc_dup4:
		case opc_set4:
			need = ip->idx + 4;
			break;

		case opc_mov1:
			need = (ip->mov.dst > ip->mov.src ? ip->mov.dst : ip->mov.src) + 1;
			break;

		case opc_mov2:
			need = (ip->mov.dst > ip->mov.src ? ip->mov.dst : ip->mov.src) + 2;
			break;

		case opc_mov4:
			need = (ip->mov.dst > ip->mov.src ? ip->mov.dst : ip->mov.src) + 4;
			break;
	}
	if (need > live) {
		return evalStop(eval, illegalMemoryAccess);
	}

	// memory read and written by the instruction
	size_t rdOffs = 0, rdSize = 0;
	size_t wrOffs = 0, wrSize = 0;
	switch (ip->opc) {
		default:
			break;

		case opc_call:
		case opc_jmpi:
			// only the functions generated for the evaluation can be invoked
			if ((size_t) stack[0] < eval->begin || (size_t) stack[0] > eval->halt) {
				return evalStop(eval, illegalInstruction);
			}
			break;

		case opc_ldis1:
		case opc_ldiu1:
			rdOffs = stack[0];
			rdSize = 1;
			break;

		case opc_ldis2:
		case opc_ldiu2:
			rdOffs = stack[0];
			rdSize = 2;
			break;

		case opc_ldi4:
			rdOffs = stack[0];
			rdSize = 4;
			break;

		case opc_ldi8:
			rdOffs = stack[0];
			rdSize = 8;
			break;

		case opc_ldiq:
			rdOffs = stack[0];
			rdSize = 16;
			break;

		case opc_sti1:
			wrOffs = stack[0];
			wrSize = 1;
			break;

		case opc_sti2:
			wrOffs = stack[0];
			wrSize = 2;
			break;

		case opc_sti4:
			wrOffs = stack[0];
			wrSize = 4;
			break;

		case opc_sti8:
			wrOffs = stack[0];
			wrSize = 8;
			break;

		case opc_stiq:
			wrOffs = stack[0];
			wrSize = 16;
			break;

		case opc_ld32:
			rdOffs = ip->rel;
			rdSize = 4;
			break;

		case opc_ld64:
			rdOffs = ip->rel;
			rdSize = 8;
			break;

		case opc_ld128:
			rdOffs = ip->rel;
			rdSize = 16;
			break;

		case opc_st32:
			wrOffs = ip->rel;
			wrSize = 4;
			break;

		case opc_st64:
			wrOffs = ip->rel;
			wrSize = 8;
			break;

		case opc_st128:
			wrOffs = ip->rel;
			wrSize = 16;
			break;

		case opc_move:
			if (ip->rel < 0) {
				rdOffs = stack[1];
				wrOffs = stack[0];
				rdSize = wrSize = -ip->rel;
			}
			else {
				rdOffs = stack[0];
				wrOffs = stack[1];
				rdSize = wrSize = ip->rel;
			}
			break;
	}
	// the variable initialized by the evaluation can be read and written
	const size_t varBeg = eval->variable != NULL ? eval->variable->offs : 0;
	const size_t varEnd = eval->variable != NULL ? varBeg + eval->variable->size : 0;
	if (rdSize > 0 && !evalInside(rdOffs, rdSize, 1, eval->limit) && !evalInside(rdOffs, rdSize, varBeg, varEnd)) {
		// not a constant (string, type, ...), then it must be a value pushed by the expression
		if (!evalInside(rdOffs, rdSize, stackTop, stackEnd)) {
			// or a constant initialized at compile time
			if (!evalInside(rdOffs, rdSize, rt->cc->constBeg, rt->cc->constEnd)) {
				return evalStop(eval, illegalMemoryAccess);
			}
		}
	}
	if (wrSize > 0 && !evalInside(wrOffs, wrSize, stackMin, stackEnd)) {
		// only the stack of the expression can be written
		if (!evalInside(wrOffs, wrSize, varBeg, varEnd)) {
			return evalStop(eval, illegalMemoryAccess);
		}
	}
	return noError;
}

/// Begin the evaluation: save the state of the code generator, the code is generated into the free memory.
static int evalEnter(ccContext ctx, struct evalContextRec *frame, symn variable) {
	rtContext rt = ctx->rt;

	memset(frame, 0, offsetOf(struct evalContextRec, saved));
	frame->state.beg = rt->_beg;
	frame->state.pc = rt->vm.pc;
	frame->state.px = rt->vm.px;
	frame->state.ss = rt->vm.ss;
	frame->state.jumps = ctx->jumps.cnt;
	frame->state.file = ctx->file;
	frame->state.line = ctx->line;
	frame->state.errors = rt->errors;
	frame->state.silenced = ctx->silenced;
	frame->state.dbg = rt->dbg;
	frame->state.main = rt->main;
	frame->state.nfc = rt->vm.nfc;

	rt->_beg = padPointer(rt->_beg, vm_mem_align);
	if (rt->_beg + 64 * vm_stk_align >= rt->_end) {
		rt->_beg = frame->state.beg;
		return 0;
	}
	if (rt->vm.nfc == NULL) {
		// the compiler is still parsing: make the native functions invokable, see: vmInit
		libc last = (libc) ctx->native->data;
		libc *calls = (libc *) rt->_beg;
		size_t count = last->offs + 1;
		if (count * sizeof(libc) >= (size_t) (rt->_end - rt->_beg)) {
			rt->_beg = frame->state.beg;
			return 0;
		}
		memset(calls, 0, count * sizeof(libc));
		for (list lst = ctx->native; lst != NULL; lst = lst->next) {
			libc call = (libc) lst->data;
			calls[call->offs] = call;
		}
		rt->_beg += count * sizeof(libc);
		rt->vm.nfc = calls;
	}

	frame->dbg.rt = rt;
	frame->dbg.debug = evalMonitor;
	frame->outer = ctx->eval;
	frame->depth = ctx->eval != NULL ? ctx->eval->depth + 1 : 1;
	frame->variable = variable;
	frame->limit = vmOffset(rt, rt->vm.nfc);

	// errors are not reported, they mean the expression is not a constant
	ctx->eval = frame;
	ctx->silenced = 0;
	rt->dbg = NULL;
	frame->begin = emit(rt, markIP);
	fixJump(rt, 0, frame->begin, -1);
	return 1;
}

/// Execute the generated code, the monitor stops it if it is not a constant.
static int evalExecute(ccContext ctx, struct evalContextRec *frame) {
	rtContext rt = ctx->rt;

	if (rt->errors != frame->state.errors || rt->vm.ss != frame->state.ss + frame->resultSize) {
		return 0;
	}
	if (!(frame->halt = emitInt(rt, opc_nfc, 0))) {
		return 0;
	}
	if ((unsigned char *) padPointer(rt->_beg, vm_mem_align) + 64 * vm_stk_align >= rt->_end) {
		// not enough memory to execute
		return 0;
	}

	struct symNode entry;
	memset(&entry, 0, sizeof(entry));
	entry.kind = ATTR_stat | KIND_fun | ATTR_ref | CAST_ptr;
	entry.offs = frame->begin;
	entry.name = tag_name_temp;

	rt->main = &entry;
	rt->dbg = &frame->dbg;
	rt->vm.px = frame->halt;
	evaluate(rt, frame->begin);
	rt->main = frame->state.main;
	return frame->done;
}

/// End the evaluation: discard the generated code, restore the state of the code generator.
static void evalLeave(ccContext ctx, struct evalContextRec *frame) {
	rtContext rt = ctx->rt;

	for (int i = frame->savedCount - 1; i >= 0; i--) {
		frame->saved[i].sym->offs = frame->saved[i].offs;
		frame->saved[i].sym->size = frame->saved[i].size;
	}
	ctx->jumps.cnt = frame->state.jumps;
	ctx->file = frame->state.file;
	ctx->line = frame->state.line;
	ctx->silenced = frame->state.silenced;
	ctx->eval = frame->outer;
	rt->errors = frame->state.errors;
	rt->main = frame->state.main;
	rt->dbg = frame->state.dbg;
	rt->vm.nfc = frame->state.nfc;
	rt->vm.pc = frame->state.pc;
	rt->vm.px = frame->state.px;
	rt->vm.ss = frame->state.ss;
	rt->_beg = frame->state.beg;
}

/** Evaluate the initializer of a static variable at compile time.
 * The memory of the variable must be allocated, on success it contains the value of the variable.
 * @param ctx Compiler context.
 * @param variable The static variable to be initialized.
 * @return non zero if the variable is initialized, no code is needed to initialize it at run time.
 */
static int evalVariable(ccContext ctx, symn variable) {
	struct evalContextRec frame;
	rtContext rt = ctx->rt;

	if (!rt->foldConst || ctx->native == NULL || ctx->eval != NULL) {
		return 0;
	}
	if (!isVariable(variable) || !isStatic(variable) || isInvokable(variable)) {
		return 0;
	}
	if (variable->init == NULL || variable->offs == 0 || variable->size == 0) {
		// uninitialized variables are reported when the code is generated
		return 0;
	}

	memset(vmPointer(rt, variable->offs), 0, variable->size);
	if (!evalEnter(ctx, &frame, variable)) {
		return 0;
	}
	int success = genDeclaration(ctx, variable, CAST_vid) != CAST_any;
	if (success && ctx->silenced != 0) {
		// the warnings are reported when the code is generated
		success = 0;
	}
	if (success && !evalExecute(ctx, &frame)) {
		success = 0;
	}
	evalLeave(ctx, &frame);

	if (!success) {
		// may be partially initialized
		memset(vmPointer(rt, variable->offs), 0, variable->size);
		return 0;
	}
	dbgInfo("%?s:%?u: %.T is constant(@%06x)", variable->file, variable->line, variable, variable->offs);
	return 1;
}

ccKind eval(ccContext ctx, astn res, astn ast) {
	struct evalContextRec frame;
	struct astNode temp;
	rtContext rt = ctx->rt;

	if (ast == NULL || ast->type == NULL) {
		fatal(ERR_INTERNAL_ERROR);
		return CAST_any;
	}

	if (res == NULL) {
		// result may be null(not needed)
		res = &temp;
	}

	symn type = ast->type;
	if (isEnumType(type)) {
		type = type->type;
	}
	ccKind cast = CAST_any;
	size_t size = 0;
	switch (castOf(type)) {
		default:
			fatal(ERR_INTERNAL_ERROR);
			return CAST_any;

		case CAST_bit:
			cast = CAST_bit;
			size = vm_stk_align;
			break;

		case CAST_i32:
		case CAST_u32:
		case CAST_i64:
		case CAST_u64:
			cast = CAST_i64;
			size = sizeof(int64_t);
			break;

		case CAST_f32:
		case CAST_f64:
			cast = CAST_f64;
			size = sizeof(float64_t);
			break;

		case CAST_ptr:
			cast = CAST_ptr;
			size = vm_ref_size;
			break;

		case CAST_vid:
		case CAST_val:
		case CAST_arr:
		case CAST_var:
		case CAST_obj:
			dbgInfo("not evaluable: %t", ast);
			return CAST_any;
	}

	if (ast->kind == TOKEN_val) {
		// literals are constants
		if (res != ast) {
			*res = *ast;
		}
		res->type = type;
		return cast;
	}

	int depth = ctx->eval != NULL ? ctx->eval->depth + 1 : 1;
	if (ctx->native == NULL || depth > maxEvalDepth) {
		// can not be evaluated
		return CAST_any;
	}
	if (cast == CAST_ptr && res == ast) {
		// references can not be replaced with their values
		return CAST_any;
	}
	symn link = linkOf(ast, 1);
	if (link != NULL && isTypename(link) && cast != CAST_ptr) {
		// typename is a reference, not a value
		return CAST_any;
	}

	// generate, execute, then discard the expression
	if (!evalEnter(ctx, &frame, NULL)) {
		return CAST_any;
	}
	frame.resultSize = size / vm_stk_align;
	frame.ast = ast;
	int success = genAst(ctx, ast, cast) == cast;
	if (success && !evalExecute(ctx, &frame)) {
		success = 0;
	}
	evalLeave(ctx, &frame);

	if (frame.error == divisionByZero) {
		error(rt, ast->file, ast->line, "Division by zero: %t", ast);
		return CAST_any;
	}
	if (!success) {
		return CAST_any;
	}
	if (cast == CAST_ptr && frame.result.ref >= frame.limit) {
		// reference to something which is not a constant
		return CAST_any;
	}

	if (res == ast) {
		// replace the expression with its value
		if (rt->vm.nfc == NULL && token_tbl[res->kind].args) {
			recycle(ctx, res->op.lhso);
			recycle(ctx, res->op.rhso);
		}
		memset(&res->stmt, 0, sizeof(res->stmt));
	}
	else {
		memset(res, 0, sizeof(struct astNode));
		res->file = ast->file;
		res->line = ast->line;
	}

	res->kind = TOKEN_val;
	res->type = type;
	switch (cast) {
		default:
			fatal(ERR_INTERNAL_ERROR);
			return CAST_any;

		case CAST_bit:
			res->cInt = frame.result.i32 != 0;
			break;

		case CAST_i64:
			res->cInt = frame.result.i64;
			break;

		case CAST_f64:
			res->cFlt = frame.result.f64;
			break;

		case CAST_ptr:
			res->cInt = frame.result.ref;
			break;
	}
	return cast;
}

int evalStatement(ccContext ctx, astn ast) {
	struct evalContextRec frame;
	rtContext rt = ctx->rt;

	if (ast == NULL || ast->type == NULL) {
		return 0;
	}
	if (ctx->native == NULL || ctx->eval != NULL) {
		// can not be executed
		return 0;
	}
	if (!evalEnter(ctx, &frame, NULL)) {
		return 0;
	}

	// messages are reported at the location of the statement
	ctx->file = ast->file;
	ctx->line = ast->line;
	ctx->raised = 0;
	frame.ast = ast;
	int success = genAst(ctx, ast, CAST_vid) == CAST_vid;
	if (success) {
		ctx->evalStatement = 1;
		success = evalExecute(ctx, &frame);
		ctx->evalStatement = 0;
	}
	evalLeave(ctx, &frame);

	if (ctx->raised > 0) {
		// the execution may be aborted by the raised error
		rt->errors += ctx->raised;
		ctx->raised = 0;
		return 1;
	}
	if (frame.error == divisionByZero) {
		error(rt, ast->file, ast->line, "Division by zero: %t", ast);
		return 1;
	}
	return success;
}

/** Reserve the memory for the object values of an enumeration, after the table of the values.
 * The instances are created by the initializer of the table: `.values[i] = object.init(type, memory)`.
 * @param ctx Compiler context.
 * @param init Initializer statements of the table.
 */
static void enumObjects(ccContext ctx, astn init) {
	rtContext rt = ctx->rt;
	if (init == NULL || init->kind != STMT_beg) {
		return;
	}
	for (astn stmt = init->stmt.stmt; stmt != NULL; stmt = stmt->next) {
		if (stmt->kind == STMT_beg) {
			enumObjects(ctx, stmt);
			continue;
		}
		astn call = stmt->kind == STMT_end ? stmt->stmt.stmt : NULL;
		if (call == NULL || call->kind != INIT_set || (call = call->op.rhso) == NULL) {
			continue;
		}
		if (call->kind != OPER_fnc || call->op.lhso == NULL || linkOf(call->op.lhso, 0) != ctx->libc_ini) {
			continue;
		}
		// `object.init(type, memory)`
		astn args = call->op.rhso;
		symn type = linkOf(args->op.lhso, 1);
		astn memory = args->op.rhso;
		if (memory->opc.args == 0) {
			// all the types are complete, the instance can be an extension of the base type
			dieif(type == NULL || type->size < vm_ref_size, ERR_INTERNAL_ERROR);
			rt->_beg = padPointer(rt->_beg, vm_mem_align);
			memory->opc.args = vmOffset(rt, rt->_beg);
			rt->_beg += type->size;
		}
	}
}

/// Check if the variable is a static table of an enumeration: the values, or the names stored after them.
static int isEnumStorage(symn var) {
	if (isEnumTable(var)) {
		return 1;
	}
	return var->owner != NULL && isTypename(var->owner) && enumNames(var->owner) == var;
}

int ccGenCode(ccContext ctx, int debug) {
	rtContext rt = ctx->rt;

	if (rt->errors != 0) {
		dieif(ctx == NULL, ERR_INTERNAL_ERROR);
		dbgTrace("can not generate code with errors");
		return rt->errors;
	}

	// leave the global scope.
	rt->main = install(ctx, tag_name_main, ATTR_stat | KIND_fun, ctx->type_fun->size, ctx->type_fun, ctx->root);
	ctx->scope = leave(ctx, ctx->genStaticGlobals ? ATTR_stat | KIND_def : KIND_def, 0, 0, NULL, NULL);
	dieif(ctx->scope != ctx->global, ERR_INTERNAL_ERROR);

	/* reorder the initialization of static variables and functions.
	 *	int f() {
	 *		static int g = 9;
	 *		// ...
	 *	}
	 *	// variable `g` must be generated before function `f` is generated
	 *	static int t[8] = {...(int i) { static int s = 3; return i * s; }};
	 *	// the generator and variable `s` must be generated and initialized before variable `t`
	 */
	if (ctx->global != NULL) {
		symn prevGlobal = NULL;

		for (symn global = ctx->global; global; global = global->global) {
			symn prevInner = NULL;

			for (symn inner = global; inner != NULL; inner = inner->global) {
				// declared inside the initializer of a member: owned by the type
				symn owner = inner->owner;
				while (owner != NULL && owner != global && isVariable(owner) && !isStatic(owner)) {
					owner = owner->owner;
				}
				if (owner == global && !isInline(inner)) {
					// logif(">", "global `%T` must be generated before `%T`", inner, global);
					if (prevGlobal == NULL || prevInner == NULL) {
						// the first globals are the builtin types, so we should never get here
						fatal("global `%T` cant be generated before `%T`", inner, global);
						return -1;
					}

					// remove inner from list
					prevInner->global = inner->global;

					// place it before its owner
					inner->global = prevGlobal->global;
					prevGlobal->global = inner;

					// continue with the next symbol
					global = prevGlobal;
					inner = prevInner;
				}
				prevInner = inner;
			}
			prevGlobal = global;
		}
	}

	// prepare to emit instructions
	if (debug && !dbgInit(rt, dbgError)) {
		return -2;
	}
	if (!vmInit(rt, NULL)) {
		return -2;
	}

	// values of enumerations are in the read only memory, initialized when the code is generated
	const size_t constBeg = vmOffset(rt, rt->_beg);
	for (symn var = ctx->global; var; var = var->global) {
		if (!isEnumTable(var)) {
			continue;
		}

		// all the types are complete, compute the size of the table
		symn array = var->type;
		struct astNode length;
		if (array->fields == NULL || eval(ctx, &length, array->fields->init) != CAST_i64) {
			fatal(ERR_INTERNAL_ERROR);
			return -1;
		}
		array->size = intValue(&length) * inlineSize(array->type);
		var->size = array->size;
		dieif(var->size <= 0, "Error `%T` size: %d", var, var->size);

		rt->_beg = padPointer(rt->_beg, vm_mem_align);
		var->offs = vmOffset(rt, rt->_beg);
		rt->_beg += var->size;

		// an enumeration is a dictionary: the names are stored after the values
		symn names = enumNames(var->owner);
		if (names != NULL) {
			dieif(names->offs != 0 || names->size <= 0, "Error `%T` offs: %d, size: %d", names, names->offs, names->size);
			names->offs = var->offs + dictKeysOffset(var->size);
			rt->_beg = (unsigned char *) vmPointer(rt, var->offs) + dictKeysOffset(var->size) + names->size;
		}
		enumObjects(ctx, var->init);

		if (rt->_beg >= rt->_end) {
			error(rt, var->file, var->line, ERR_MEMORY_OVERRUN);
			return -3;
		}
		dbgInfo("Enum `%T` offs: %d, size: %d", var, var->offs, var->size);
	}

	// constants: static immutable variables, if their initializer can be evaluated at compile time
	rt->_beg = padPointer(rt->_beg, vm_mem_align);
	ctx->constBeg = ctx->constEnd = vmOffset(rt, rt->_beg);
	for (symn var = ctx->global; var; var = var->global) {
		if (!isVariable(var) || !isStatic(var) || isMutable(var) || isEnumStorage(var)) {
			continue;
		}
		dieif(var->offs != 0, "Error `%T` offs: %d", var, var->offs);    // already generated ?
		if (var->size <= 0) {
			continue;
		}

		unsigned char *beg = rt->_beg;
		rt->_beg = padPointer(rt->_beg, vm_mem_align);
		if (rt->_beg + var->size >= rt->_end) {
			rt->_beg = beg;
			continue;
		}
		var->offs = vmOffset(rt, rt->_beg);
		rt->_beg += var->size;

		// the value can be written only by the initializer, the previous constants are read only
		rt->vm.ro = var->offs;
		if (!evalVariable(ctx, var)) {
			// not a constant: allocate it with the variables, initialize it at run time
			rt->_beg = beg;
			var->offs = 0;
			continue;
		}
		// the following constants can be initialized using its value
		ctx->constEnd = vmOffset(rt, rt->_beg);
		dbgInfo("Const `%T` offs: %d, size: %d", var, var->offs, var->size);
	}

	//~ read only memory ends here.
	//~ strings, types, add(constants, functions, enums, ...)
	rt->_beg = padPointer(rt->_beg, vm_mem_align);
	rt->vm.ro = emit(rt, markIP);
	rt->vm.cs = rt->vm.ds = 0;

	// static variables & functions
	for (symn var = ctx->global; var; var = var->global) {

		if (var == rt->main || isInline(var)) {
			// exclude main and inline symbols
			continue;
		}

		if (isTypename(var)) {
			// types are "generated" when they are declared
			dieif(var->offs == 0, ERR_INTERNAL_ERROR);
			dieif(!isStatic(var), ERR_INTERNAL_ERROR);
			continue;
		}

		if (!isStatic(var)) {
			// exclude non static variables
			continue;
		}

		if (isEnumStorage(var)) {
			// values of enumerations are in the read only memory
			dieif(var->offs == 0, ERR_INTERNAL_ERROR);
			continue;
		}

		if (isVariable(var) && var->offs != 0) {
			// constant, initialized at compile time
			continue;
		}

		dieif(var->offs != 0, "Error `%T` offs: %d", var, var->offs);    // already generated ?

		// align memory. Speed up read, write and execution.
		rt->_beg = padPointer(rt->_beg, vm_mem_align);

		if (isFunction(var)) {
			if (!genFunction(ctx, var)) {
				continue;
			}
			rt->vm.cs += var->size;
		}
		else if (isVariable(var)) {
			dieif(var->size <= 0, "Error `%T` size: %d", var, var->size);    // instance of void ?

			// allocate the memory for the global variable
			var->offs = vmOffset(rt, rt->_beg);
			rt->_beg += var->size;

			if (rt->_beg >= rt->_end) {
				error(rt, var->file, var->line, ERR_MEMORY_OVERRUN);
				return -3;
			}
			rt->vm.ds += var->size;
		}
		else {
			fatal(ERR_INTERNAL_ERROR);
			return -1;
		}

		dbgInfo("Global `%T` offs: %d, size: %d", var, var->offs, var->size);
	}

	// initialize the values of the enumerations: generate, execute, then discard the initializer
	rt->main->fields = ctx->global;
	for (symn var = ctx->global; var; var = var->global) {
		if (!isEnumStorage(var)) {
			continue;
		}
		int errors = rt->errors;
		size_t readOnly = rt->vm.ro;
		size_t pc = rt->vm.pc, px = rt->vm.px, ss = rt->vm.ss;
		size_t dbgStmt = rt->dbg ? rt->dbg->statements.cnt : 0;

		rt->_beg = padPointer(rt->_beg, vm_mem_align);
		size_t begin = emit(rt, markIP);
		rt->main->offs = begin;
		fixJump(rt, 0, begin, 0);

		// the values can be written only by the initializer, the previous enumerations are read only
		rt->vm.ro = var->offs;
		if (!genDeclaration(ctx, var, CAST_vid)) {
			if (errors == rt->errors) {
				error(rt, var->file, var->line, ERR_EMIT_VARIABLE, var);
			}
			dbgTraceAst(var->tag);
			return -4;
		}
		addDbgStatement(rt, begin, emit(rt, markIP), var->tag);
		rt->vm.px = emitInt(rt, opc_nfc, 0);
		vmError error = evaluate(rt, begin);

		rt->_beg = vmPointer(rt, begin);
		rt->vm.ro = readOnly;
		rt->vm.pc = pc;
		rt->vm.px = px;
		rt->vm.ss = ss;
		if (rt->dbg != NULL) {
			rt->dbg->statements.cnt = dbgStmt;
		}
		if (error != noError) {
			error(rt, var->file, var->line, ERR_EMIT_VARIABLE, var);
			return -4;
		}
	}

	// the values of the enumerations are constants from now on
	ctx->constBeg = constBeg;

	// execute the static statements: `static assert(...)`, the constants and functions are generated
	for (astn stmt = ctx->staticHead; stmt != NULL; stmt = stmt->next) {
		if (!evalStatement(ctx, stmt)) {
			error(rt, stmt->file, stmt->line, ERR_INVALID_CONST_EXPR, stmt->stmt.stmt);
		}
	}

	size_t dbgStmt = rt->dbg ? rt->dbg->statements.cnt : 0;
	rt->main->offs = emit(rt, markIP);
	if (ctx->root != NULL) {
		// reset the stack
		fixJump(rt, 0, 0, 0);

		dieif(ctx->root->kind != STMT_beg, ERR_INTERNAL_ERROR);

		// generate static variable initializations
		for (symn var = ctx->global; var; var = var->global) {
			if (!isVariable(var) || isEnumStorage(var)) {
				continue;
			}
			if (evalInside(var->offs, var->size, ctx->constBeg, ctx->constEnd) || evalVariable(ctx, var)) {
				// initialized at compile time
				continue;
			}
			int errors = rt->errors;
			size_t begin = emit(rt, markIP);
			if (!genDeclaration(ctx, var, CAST_vid)) {
				if (errors == rt->errors) {
					error(rt, var->file, var->line, ERR_EMIT_VARIABLE, var);
				}
				dbgTraceAst(var->tag);
				return -4;
			}
			addDbgStatement(rt, begin, emit(rt, markIP), var->tag);
		}

		// CAST_vid clears the stack
		if (!genAst(ctx, ctx->root, ctx->genStaticGlobals ? CAST_vid : CAST_val)) {
			dbgTraceAst(ctx->root);
			return -5;
		}

		if (ctx->jumps.cnt > 0) {
			jumpToFix jmp = getBuff(&ctx->jumps, 0);
			fatal(ERR_INTERNAL_ERROR": invalid jump: `%t`", jmp->node);
			return -6;
		}
	}

	// program entry(main()) and exit(halt())
	rt->vm.px = emitInt(rt, opc_nfc, 0);
	rt->vm.pc = rt->main->offs;
	rt->vm.ss = 0;

	// build the main initializer function.
	rt->main->size = emit(rt, markIP) - rt->main->offs;
	rt->main->fields = ctx->global;
	rt->main->fmt = rt->main->name;
	rt->main->unit = ctx->unit;

	rt->vm.cs += rt->main->size;

	addDbgStatement(rt, rt->vm.px, emit(rt, markIP), NULL);
	if (rt->dbg != NULL) {
		for (size_t i = dbgStmt; i < rt->dbg->statements.cnt; i++) {
			dbgn dbg = getBuff(&rt->dbg->statements, i);
			dbg->fun = rt->main;
		}
	}

	if (rt->dbg != NULL) {
		// TODO: replace bubble sort with qsort
		struct arrBuffer *codeMap = &rt->dbg->statements;
		for (size_t i = 0; i < codeMap->cnt; ++i) {
			for (size_t j = i; j < codeMap->cnt; ++j) {
				dbgn a = getBuff(codeMap, i);
				dbgn b = getBuff(codeMap, j);
				if (a->end > b->end) {
					memSwap(a, b, sizeof(struct dbgNode));
				}
				else if (a->end == b->end) {
					if (a->start < b->start) {
						memSwap(a, b, sizeof(struct dbgNode));
					}
				}
			}
		}
	}

	return rt->errors;
}
