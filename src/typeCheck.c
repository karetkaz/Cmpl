#include "printer.h"
#include "compiler.h"
#include "tree.h"
#include "type.h"

// determine the resulting type of a OP b
// TODO: remove this, and declare each operator in the language
static symn promote(ccContext cc, symn lht, symn rht) {
	if (rht == NULL) {
		return NULL;
	}
	switch (refCast(rht)) {
		default: break;
		case CAST_i32:
		case CAST_u32:
			if (rht->size < 4 && cc != NULL) {
				rht = cc->type_i32;
			}
	}

	if (lht == NULL) {
		return rht;
	}
	switch (refCast(lht)) {
		default: break;
		case CAST_i32:
		case CAST_u32:
			if (lht->size < 4 && cc != NULL) {
				lht = cc->type_i32;
			}
	}

	if (lht == rht) {
		return rht;
	}
	switch (refCast(rht)) {
		default: break;

		case CAST_val:
			if (cc != NULL && lht == cc->type_ptr) {
				// ex: null == x
				return lht;
			}
			break;

		case CAST_ptr:
		case CAST_obj:
			switch (refCast(lht)) {
				default: break;

				case CAST_val:
					if (cc != NULL && rht == cc->type_ptr) {
						// ex: x == pointer(y)
						return rht;
					}
					break;

				case CAST_ptr:
				case CAST_obj:
					return rht;
			}
			break;

		case CAST_i32:
		case CAST_i64:
		case CAST_u32:
		case CAST_u64:
			switch (refCast(lht)) {
				default: break;
				case CAST_i32:
				case CAST_i64:
					// prefer unsigned in case the same size
					return lht->size > rht->size ? lht : rht;

				case CAST_u32:
				case CAST_u64:
					// prefer unsigned in case the same size
					return lht->size >= rht->size ? lht : rht;

				case CAST_f32:
				case CAST_f64:
					return lht;
			}
			break;

		case CAST_f32:
		case CAST_f64:
			switch (refCast(lht)) {
				default: break;

				case CAST_i32:
				case CAST_i64:
				case CAST_u32:
				case CAST_u64:
					return rht;

				case CAST_f32:
				case CAST_f64:
					return lht->size >= rht->size ? lht : rht;
			}
			break;
	}
	return NULL;
}

/// Check if the immutable value becomes writable through the variable: reference, slice or pointer.
static int isMutableRefToConst(symn variable, astn value) {
	symn type = variable->type;
	if (type == NULL) {
		return 0;
	}
	if (isArrayType(type)) {
		if (isFixedSizeArray(type) && !isIndirect(variable)) {
			// the elements are copied: `int a[4] = immutable_array;`
			return 0;
		}
		return isConstRef(value, 1);
	}
	if (isIndirect(variable) && !isIndirect(type)) {
		// value referenced: `int a& = immutable.member;`
		return isConstRef(value, 0);
	}
	// note: the mutability of the variable does not cover the mutability of the members of an object
	return 0;
}

ccKind canAssign(ccContext ctx, symn variable, astn value, int mode) {
	if (variable == NULL || value == NULL || value->type == NULL) {
		dieif(!variable, ERR_INTERNAL_ERROR);
		dieif(!value, ERR_INTERNAL_ERROR);
		return CAST_any;
	}

	symn valType = value->type;
	symn valueRef = NULL;
	switch (value->kind) {
		default:
			break;

		case TOKEN_var:
		case OPER_adr:
		case OPER_dot:
			valueRef = linkOf(value, 0);
			break;
	}

	symn varType = variable->type;
	if (isTypename(variable)) {
		// canAssign(ctx, int32, 0, strict)
		varType = variable;
	}

	if (valueRef != NULL && isEnumType(valueRef) && isArrayType(varType)) {
		// an enumeration is an array of its values: `int values[] = Enum;`
		symn values = enumValues(valueRef);
		if (values != NULL) {
			valType = values->type;
			valueRef = values;
		}
	}

	if (mode & ATTR_mut) {
		if (valueRef != NULL && isMutable(variable) && isIndirect(variable) && !isMutable(valueRef) && isVariable(valueRef)) {
			// disable writing to an immutable var through a mutable reference: `int a& = immutable_int;`
			return CAST_any;
		}
		if (isMutable(variable) && isVariable(variable) && isMutableRefToConst(variable, value)) {
			// disable writing to immutable elements or members: `int a[] = immutable_array;`, `int a& = immutable.member;`
			return CAST_any;
		}
		if (valueRef == NULL && isMutable(variable) && isIndirect(variable) && !isObjectType(variable->type) && !isArrayType(variable->type) && valType != ctx->type_ptr && valType != variable->type) {
			// the assigned value is not a variable: `int a& = 3 + 5;`
			return CAST_any;
		}
		mode &= ~ATTR_mut;
	}

	if (mode & ATTR_opt) {
		if (valueRef != NULL && !isOptional(variable) && isIndirect(variable) && isOptionalVar(value)) {
			// cannot assign an optional value to a non-optional variable: `int a! = null;`
			return CAST_any;
		}
		mode &= ~ATTR_opt;
	}

	dieif(varType == NULL, ERR_INTERNAL_ERROR);

	ccKind varCast = castOf(variable);
	if (mode == 0 && varType != variable && (varCast == CAST_ptr || varCast == CAST_obj)) {
		mode = CAST_ptr;
	}

	if (isIndirect(variable) && !isEnumType(varType) && (valType == ctx->type_ptr || valType == ctx->type_var)) {
		// FIXME: pointers and variants can be assigned to any reference
		return refCast(varType);
	}

	// functions can be assigned only if the parameter types match
	if (variable->type == ctx->type_fun) {
		if (valueRef == NULL || (valueRef->type != ctx->type_fun && enumSignature(valueRef->type) == NULL)) {
			// function can be assigned to function
			return CAST_any;
		}

		symn arg1 = variable->params;
		symn arg2 = valueRef->params;
		struct astNode temp = {0};

		temp.kind = TOKEN_var;
		temp.type = varType;
		temp.id.link = variable;

		while (arg1 != NULL && arg2 != NULL) {
			temp.type = arg2->type;
			temp.file = value->file;
			temp.line = value->line;
			temp.id.link = arg2;

			if (isIndirect(arg1) != isIndirect(arg2)) {
				dbgInfo("%T ~ %T", arg1, arg2);
				break;
			}
			// todo: isMutable, isOptional, isIndirect should be handled by canAssign
			if (isOptional(arg1) && !isOptional(arg2)) {
				// cannot assign an optional value to a non-optional variable: `int a! = null;`
				dbgInfo("%T ~ %T", arg1, arg2);
				break;
			}
			if (!canAssign(ctx, arg1, &temp, ATTR_mut | /*ATTR_opt |*/ CAST_ptr)) {
				dbgInfo("%T ~ %T", arg1, arg2);
				break;
			}

			arg1 = arg1->next;
			arg2 = arg2->next;
		}

		if (arg1 != NULL || arg2 != NULL) {
			dbgInfo("%T ~ %T", arg1, arg2);
			return CAST_any;
		}

		if (enumSignature(valueRef->type) != NULL) {
			// value of a function enumeration: `float64 ease(float64 t) = Easing.quad;`
			return CAST_ptr;
		}

		// function is by ref
		mode = CAST_ptr;
	}

	// assigning a value to an object or base type
	if (castOf(varType) == CAST_obj) {
		if (isEnumType(valType) && isObjectType(valType->type)) {
			// value of an object enumeration assigned to one of its base types: `object obj = Enum.value;`
			valType = valType->type;
		}
		for (symn sym = valType; sym != NULL; sym = sym->type) {
			if (sym == varType) {
				return varCast;
			}
			// TODO: there should be a check if object is in the type hierarchy
			if ((varCast != CAST_ptr && varCast != CAST_obj) || (castOf(sym) != CAST_ptr && castOf(sym) != CAST_obj)) {
				// check base type only if it is a reference type
				break;
			}
			if (isArrayType(sym)) {
				break;
			}
			if (isFunction(sym)) {
				break;
			}
			if (sym == ctx->type_rec) {
				// typename is the last type in the chain
				break;
			}
		}
	}

	// Assign enum
	if (castOf(varType) == CAST_enm) {
		if (valType == ctx->emit_opc) {
			// explicit conversion with the result of an inline expression: `Enum e = inline(int32(1));`
			return refCast(varType);
		}
		if (valueRef == ctx->null_ref && isOptional(variable) && isIndirect(variable)) {
			// optional enumeration variable: `Enum value? = null;`
			return CAST_ptr;
		}
		if (valueRef != NULL) {
			// Enum eVal = Enum.value;
			// Enum eVar = eVal;
			if (varType != valueRef->type && varType != valueRef->owner) {
				return CAST_any;
			}
			// value type might be the base type of the enum.
			if (varType == valueRef->type) {
				valType = valueRef->type;
			}
		}
		mode = CAST_enm;
	}

	// Assign array
	if (castOf(varType) == CAST_arr) {
		if (valueRef == ctx->null_ref) {
			// todo: do not allow assigning null to array
			return castOf(varType);
		}
		struct astNode temp = {0};
		temp.kind = TOKEN_var;
		temp.type = valType->type;
		temp.id.link = NULL;
		temp.id.name = ".generated token";

		//~ check if subtypes are assignable
		if (canAssign(ctx, varType->type, &temp, mode)) {
			// assign to dynamic array
			if (varType->init == NULL) {
				return CAST_arr;
			}
			if (varType->size == valType->size) {
				// TODO: return <?>
				return KIND_var;
			}
		}

		if (mode == 0) {
			return canAssign(ctx, variable->type, value, mode);
		}
	}

	if (mode == 0 && valType == ctx->emit_opc) {
		// can assign with result of inline expression, only if is the same size (checked at code generation)
		// vec4f x = inline(f32(0), f32(1), f32(2), f32(0));
		return refCast(varType);
	}

	if (mode == 0 && valType == ctx->type_vid && value->kind == STMT_beg) {
		// can assign with initializer: `Complex x = {re: 2, im: 0};`
		return refCast(varType);
	}

	if (valueRef != NULL && (varType == ctx->type_ptr || varType == ctx->type_var)) {
		// assigning a variable to a pointer or variant:
		// pointer x = value
		// variant x = value
		return refCast(varType);
	}

	if (varType == valType) {
		return refCast(varType);
	}

	if (isEnumType(valType) && valType->type == varType) {
		// value of an enumeration assigned to its base type: `Info info = Enum.value;`
		return refCast(varType);
	}

	// one of the types is a static extension over a base type
	if (valType->size == varType->size) {
		symn valBase = staticBaseType(valType);
		symn varBase = staticBaseType(varType);
		if (valBase != NULL && valBase == varBase) {
			return refCast(valBase);
		}
	}

	if (mode == 0 && (varType = promote(ctx, varType, valType)) != NULL) {
		// TODO: remove promotion, check implicit casts: `inline float32?(int32 value) = ...`
		return refCast(varType);
	}

	dbgInfo("%?s:%?u: %T := %T(%t)", value->file, value->line, variable, valType, value);
	return CAST_any;
}

/// Check if one side is `null`, the other one an optional reference to a value: `int32 value? = ...; value != null`
static int isOptionalValueNull(ccContext ctx, astn lhs, astn rhs) {
	symn lVar = linkOf(lhs, 0);
	symn rVar = linkOf(rhs, 0);
	if (lVar == ctx->null_ref) {
		lVar = rVar;
	}
	else if (rVar != ctx->null_ref) {
		return 0;
	}
	if (lVar == NULL || lVar == ctx->null_ref || !isVariable(lVar) || !isIndirect(lVar)) {
		return 0;
	}
	// references to objects and record enumerations are already compared as pointers
	return lVar->type != NULL && !isIndirect(lVar->type) && !isArrayType(lVar->type);
}

/// Check if the symbol is a value declared in the enumeration (not `length` or a hidden table).
static int isEnumMember(symn enm, symn sym) {
	if (sym->name == NULL || !isInline(sym)) {
		return 0;
	}
	if (isInvokable(sym)) {
		// member of a function enumeration
		return sym->type == enm && sym->params == enumSignature(enm);
	}
	return sym->init != NULL && sym->init->type == enm;
}

astn enumLookupRequired(ccContext ctx, astn ast) {
	while (ast != NULL) {
		switch (ast->kind) {
			default:
				return NULL;

			case OPER_idx:
				ast = ast->op.lhso;
				break;

			case OPER_fnc:
				if (ast->op.lhso == NULL) {
					// parenthesised expression or cast
					ast = ast->op.rhso;
					break;
				}
				if (ctx->libc_enm == NULL || linkOf(ast->op.lhso, 0) != ctx->libc_enm) {
					return NULL;
				}
				// the last argument
				ast = ast->op.rhso;
				return ast != NULL && ast->kind == OPER_com ? ast->op.rhso : NULL;
		}
	}
	return NULL;
}

/** Look up the value of an enumeration by name.
 * constant name: `Enum["Red"]` is resolved at compile time to `Enum.Red`.
 * runtime name: `Enum[name]` is searched in the members, aborting with index out of bounds if not found,
 *   an optional target receives null instead: `Enum value? = Enum[name];`.
 */
static symn typeCheckEnumName(ccContext ctx, symn loc, astn ast, symn enm, int raise) {
	astn name = ast->op.rhso;
	if (name->kind == TOKEN_val && name->type == ctx->type_str) {
		for (symn field = enm->fields; field != NULL; field = field->next) {
			if (!isEnumMember(enm, field) || strcmp(field->name, name->id.name) != 0) {
				continue;
			}
			// replace with the value: `Enum.Red`
			astn member = tagNode(ctx, field->name);
			member->file = name->file;
			member->line = name->line;
			ast->kind = OPER_dot;
			ast->op.rhso = member;
			ast->type = NULL;
			return typeCheck(ctx, loc, ast, raise);
		}
		if (raise) {
			error(ctx->rt, name->file, name->line, ERR_ENUM_NAME_UNDEFINED, name->id.name, enm);
		}
		return NULL;
	}

	symn values = enumValues(enm);
	if (values == NULL || ctx->libc_enm == NULL || !(isDynamicSizeArray(name->type) || isFixedSizeArray(name->type))) {
		if (raise) {
			error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
		}
		return NULL;
	}

	// runtime name: `(base[*])(.enumLookup(Enum, name, required))[0]`
	astn type = lnkNode(ctx, enm);
	astn required = intNode(ctx, 1);
	type->type = ctx->type_rec;
	required->type = ctx->type_bol;
	astn args = argNode(ctx, argNode(ctx, type, name), required);
	astn call = opNode(ctx, ctx->type_ptr, OPER_fnc, lnkNode(ctx, ctx->libc_enm), args);
	type->file = required->file = call->file = ast->file;
	type->line = required->line = call->line = ast->line;

	if (enumSignature(enm) != NULL || isObjectType(values->type->type)) {
		// the value of a function or object enumeration is the reference itself: `(Enum)(...)`
		ast->kind = OPER_fnc;
		ast->op.lhso = NULL;
		ast->op.rhso = castTo(ctx, call, enm);
		ast->type = enm;
		return enm;
	}

	// the result is a reference to the element of the values table: `base[*]`
	symn base = values->type->type;
	symn reference = newSymn(ctx, ATTR_stat | KIND_typ | CAST_arr);
	reference->offs = vmOffset(ctx->rt, reference);
	reference->size = ctx->type_ptr->size;
	reference->type = base;

	astn element = opNode(ctx, base, OPER_idx, castTo(ctx, call, reference), intNode(ctx, 0));
	element->file = ast->file;
	element->line = ast->line;
	if (isEnumReference(enm)) {
		// the value of a record enumeration is a reference to the element: `(Enum)(...[0])`
		ast->kind = OPER_fnc;
		ast->op.lhso = NULL;
		ast->op.rhso = element;
	} else {
		ast->op.lhso = element->op.lhso;
		ast->op.rhso = element->op.rhso;
	}
	ast->type = enm;
	return enm;
}

static symn typeCheckRef(ccContext ctx, symn loc, astn ref, astn args, ccKind filter, int raise) {
	dieif(ctx->rt->vm.nfc, "Compiler state closed");
	if (ref == NULL || ref->kind != TOKEN_var) {
		dbgTraceAst(ref);
		return NULL;
	}

	symn sym = NULL;
	if (ref->id.link != NULL) {
		sym = ref->id.link;
	}
	else if (loc != NULL) {
		if (!isTypename(loc)) {
			// try to lookup members first.
			sym = lookup(ctx, loc->type->fields, ref, args, KIND_var, 0);
			if (sym == NULL) {
				// length of fixed size array is an inline static value
				sym = lookup(ctx, loc->type->fields, ref, args, 0, 0);
			}
			if (sym == NULL && isEnumType(loc->type)) {
				// members of the base type: `Enum value = ...; value.member`
				sym = lookup(ctx, loc->type->type->fields, ref, args, KIND_var, 0);
			}
		}

		if (sym == NULL && isTypename(loc) && isEnumType(loc) && (filter & ATTR_stat) == 0) {
			// members of the base type: `Enum.value.member`, `Enum[i].member`
			sym = lookup(ctx, loc->fields, ref, args, filter, 0);
			if (sym == NULL) {
				sym = lookup(ctx, loc->type->fields, ref, args, filter, 0);
			}
		}

		if (sym == NULL) {
			sym = lookup(ctx, loc->fields, ref, args, filter, raise);
		}
	}
	else {
		// first lookup in the current scope
		loc = ctx->symbolStack[ref->id.hash % lengthOf(ctx->symbolStack)];
		sym = lookup(ctx, loc, ref, args, 0, 0);

		// lookup parameters, fields, etc.
		for (loc = ctx->owner; loc != NULL; loc = loc->owner) {
			if (sym != NULL && sym->nest > loc->nest) {
				// symbol found: scope is higher than this parameter
				break;
			}
			symn field = lookup(ctx, loc->fields, ref, args, 0, 0);
			if (field == NULL) {
				// symbol was not found at this location
				continue;
			}
			sym = field;
		}
	}

	if (sym == NULL) {
		if (raise) {
			if (loc == NULL) {
				loc = ctx->symbolStack[ref->id.hash % lengthOf(ctx->symbolStack)];
			}
			// lookup again to raise the error
			lookup(ctx, loc, ref, args, 0, raise);
		}
		return NULL;
	}

	if (args != NULL && isInvokable(sym)) {
		astn arg = chainArgs(args);
		if (args == ctx->void_tag) {
			arg = NULL;
		}
		symn prm = sym->params->next;   // skip to first parameter
		if (sym == ctx->libc_dbg) {
			prm = prm->next;            // skip hidden param: file
			prm = prm->next;            // skip hidden param: line
		}
		astn firstArg = arg;
		while (arg != NULL && prm != NULL) {
			// parameter is a value passed by reference: `int a&` / `int a!`
			int refParam = isIndirect(prm) && !isIndirect(prm->type);
			// parameter the function may change: `&` is the call site hint for these
			int mutableRef = isMutable(prm) && (prm->kind & ARGS_varg) == 0
				&& (refParam || isArrayType(prm->type) || isIndirect(prm->type));

			if (arg->kind == OPER_adr) {
				astn varg = arg->op.rhso;
				symn ref = linkOf(arg, 1);
				if (!mutableRef) {
					error(ctx->rt, arg->file, arg->line, ERR_ARGUMENT_BY_REF, arg, sym);
				}
				else if (varg == NULL || (varg->kind != TOKEN_var && varg->kind != OPER_dot && varg->kind != OPER_idx)) {
					// there is no variable behind the reference to be changed: `incr(&(x + 1))`
					error(ctx->rt, arg->file, arg->line, ERR_ARGUMENT_NOT_VARIABLE, arg, sym);
				}
				else if (isMutableRefToConst(prm, varg)) {
					// immutable variable, member or element: `incr(&constant.member)`, `fill(&constants)`
					error(ctx->rt, arg->file, arg->line, ERR_ARGUMENT_NOT_MUTABLE, arg, sym);
				}
				else if (ref != NULL && !isMutable(ref) && !isArrayType(ref->type) && !isIndirect(ref->type)) {
					// note: for objects the mutability of the variable does not cover the mutability of the members
					error(ctx->rt, arg->file, arg->line, ERR_ARGUMENT_NOT_MUTABLE, arg, sym);
				}
			}
			else if (mutableRef) {
				// mutable reference arguments must be given as: `&var` (except the receiver: `var.method()`)
				if (!(filter == ARGS_this && arg == firstArg)) {
					warn(ctx->rt, arg->file, arg->line, WARN_PASS_ARG_BY_REF, arg, sym);
				}
				symn ref = linkOf(arg, 1);
				if (isMutableRefToConst(prm, arg)) {
					// immutable variable, member or element: `incr(constant.member)`, `fill(constants)`
					error(ctx->rt, arg->file, arg->line, ERR_ARGUMENT_NOT_MUTABLE, arg, sym);
				}
				else if (ref != NULL && isVariable(ref) && !isMutable(ref)
						&& !isArrayType(ref->type) && !isIndirect(ref->type)) {
					// note: for objects the mutability of the variable does not cover the mutability of the members
					error(ctx->rt, arg->file, arg->line, ERR_ARGUMENT_NOT_MUTABLE, arg, sym);
				}
			}

			if ((prm->kind & ARGS_varg) == ARGS_varg) {
				arg = arg->next;
				continue;
			}
			arg = arg->next;
			prm = prm->next;
		}
		if (prm && (prm->kind & ARGS_varg) == ARGS_varg) {
			prm = prm->next;
		}
		dieif(arg || prm, ERR_INTERNAL_ERROR": %t(%t)[%t => %T]", ref, args, arg, prm);
	}

	// raise error or warning if accessing private symbols
	if (sym->unit != ctx->unit && sym->doc == NULL) {
		raiseLevel level = ref->file == NULL ? raiseDebug : ctx->errPrivateAccess ? raiseError : raiseWarn;
		printLog(ctx->rt, level, ref->file, ref->line, ERR_PRIVATE_DECLARATION, sym);
		if (sym->file && sym->line) {
			printLog(ctx->rt, level, sym->file, sym->line, INFO_PREVIOUS_DEFINITION, sym);
		}
	}

	dieif(ref->kind != TOKEN_var, ERR_INTERNAL_ERROR);
	ref->id.link = sym;
	ref->type = sym->type;
	addUsage(sym, ref);

	if (args != NULL) {
		if (isInvokable(sym)) {
			// resulting type is the type of result parameter
			return sym->params->type;
		}
		if (isTypename(sym)) {
			// resulting type is the type of the cast
			return sym;
		}
	}
	else if (isInline(sym) && sym->init != NULL && !isInvokable(sym)) {
		// resulting type is the type of the inline expression
		return sym->init->type;
	}
	if (castOf(sym) == CAST_obj && isTypename(sym)) {
		// the type is a typename, not the next base in the inheritance chain
		ref->type = ctx->type_rec;
		return ctx->type_rec;
	}
	return sym->type;
}

symn typeCheck(ccContext ctx, symn loc, astn ast, int raise) {
	symn lType = NULL;
	symn rType = NULL;
	symn type = NULL;
	astn tag = NULL;
	astn arg = NULL;

	if (ast == NULL) {
		logif("fatal", ERR_INTERNAL_ERROR);
		return NULL;
	}

	// do not type-check again
	if (ast->type != NULL) {
		return ast->type;
	}

	switch (ast->kind) {
		default:
			fatal(ERR_INTERNAL_ERROR);
			return NULL;

		case OPER_fnc: {
			astn ref = ast->op.lhso;
			astn args = ast->op.rhso;

			if (ref == NULL && args == NULL) {
				// int a = ();
				if (raise) {
					error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
				}
				dbgTraceAst(ast);
				return NULL;
			}
			if (ref == NULL) {
				// int a = (3 + 6);
				rType = typeCheck(ctx, loc, args, raise);
				ast->op.rhso = castTo(ctx, args, rType);
				ast->type = rType;
				return rType;
			}
			if (args == NULL) {
				// int a = func();
				args = ctx->void_tag;
			}

			if (ref->kind == RECORD_kwd) {
				// typename t = struct(a);
				rType = typeCheck(ctx, loc, args, 0);
				if (rType == NULL) {
					// hack: the expression can not be type checked
					args->type = ctx->null_ref;
				}
				if (ast->op.rhso == NULL) {
					ast->op.rhso = args;
				}

				ref->type = ast->type = ctx->type_rec;
				return ast->type;
			}
			if (ref->kind == STATIC_kwd) {
				// int n = static(a + 9); the value is evaluated by the code generator
				if (args == ctx->void_tag || args->kind == OPER_com) {
					if (raise) {
						error(ctx->rt, ast->file, ast->line, ERR_INVALID_CONST_EXPR, ast);
					}
					dbgTraceAst(ast);
					return NULL;
				}
				rType = typeCheck(ctx, loc, args, raise);
				if (rType == NULL) {
					dbgTraceAst(ast);
					return NULL;
				}
				ast->op.rhso = castTo(ctx, args, rType);
				ref->type = ast->type = rType;
				return rType;
			}
			if (ref->kind == INLINE_kwd) {
				// emit may contain instructions, but those are hidden in emit (like: emit.i64.sub).
				typeCheck(ctx, ctx->emit_opc, args, 0);

				// lookup first in emit scope, then what failed in current scope
				rType = typeCheck(ctx, loc, args, raise);

				if (rType == NULL) {
					dbgTraceAst(ast);
					return NULL;
				}

				ref->type = ast->type = ctx->emit_opc;
				return ast->type;
			}
			if (ref->kind == TOKEN_var) {
				type = ctx->symbolStack[ref->id.hash % lengthOf(ctx->symbolStack)];
				lookup(ctx, type, ref, NULL, 0, 0);
			}

			// lookup arguments in the current scope
			rType = typeCheck(ctx, loc, args, raise);
			if (rType == NULL) {
				dbgTraceAst(ast);
				return NULL;
			}

			if (ref->kind == OPER_dot) {    // float32.sin(args)
				if (!typeCheck(ctx, loc, ref->op.lhso, raise)) {
					dbgTraceAst(ast);
					return NULL;
				}
				loc = linkOf(ref->op.lhso, 1);
				if (loc != NULL && isTypename(loc)) {
					ref->type = ctx->type_fun;
					ref = ref->op.rhso;
				}
				else {
					/* lookup order for `a.add(b)`
						1. search for matching method: `a.add(b)`
						2. search for extension method: `add(a, b)`
						3. search for virtual method: `a.add(a, b)`
						4. search for static method: `T.add(a, b)`
					*/

					if (loc == NULL) {
						// in case `a` is an expression use its type
						loc = ref->op.lhso->type;
					}

					// 1. search for the matching method: a.add(b)
					type = typeCheckRef(ctx, loc, ref->op.rhso, args, KIND_var, 0);
					if (type != NULL) {
						ref->type = type;
						dbgInfo("exact function: %t", ast);
						return ast->type = type;
					}

					astn argThis = ref->op.lhso;
					// convert instance to parameter and try to lookup again
					if (args == ctx->void_tag) {
						args = argThis;
					}
					else {
						args = argNode(ctx, argThis, args);
					}
					ref = ref->op.rhso;

					// 2. search for extension method: add(a, b)
					type = typeCheckRef(ctx, NULL, ref, args, ARGS_this, 0);
					if (type != NULL) {
						ast->op.lhso = ref;
						ast->op.rhso = args;
						dbgInfo("extension function: %t", ast);
						return ast->type = type;
					}

					// 3. search for virtual method: a.add(a, b)
					// 4. search for static method: T.add(a, b)
					type = typeCheckRef(ctx, loc, ref, args, ARGS_this, raise);
					if (type != NULL) {
						ast->op.rhso = args;
						ast->op.lhso->type = type;
						if (isStatic(linkOf(ref, 0))) {
							// replace variable with typename for case 4.
							ast->op.lhso->op.lhso = lnkNode(ctx, loc->type);
						}
						return ast->type = type;
					}

					ast->type = type;
					return type;
				}
			}

			if (loc != NULL && isTypename(loc)) {
				// lookup only static members
				type = typeCheckRef(ctx, loc, ref, args, ATTR_stat, raise);
			} else {
				type = typeCheckRef(ctx, loc, ref, args, 0, raise);
			}
			if (type == NULL) {
				dbgTraceAst(ast);
				return NULL;
			}
			ast->type = type;
			return type;
		}

		case OPER_dot:
			if (loc == ctx->emit_opc && ast->op.lhso->kind == TOKEN_var) {
				// Fixme: if we have add.i32 and add was already checked, force a new lookup
				ast->op.lhso->type = NULL;
				ast->op.lhso->id.link = NULL;
			}
			lType = typeCheck(ctx, loc, ast->op.lhso, raise);
			// if left side is a function or emit, we need to lookup parameters declared for the function
			loc = linkOf(ast->op.lhso, 1);
			if (loc == NULL) {
				loc = lType;
			}
			if (isTypeExpr(ast->op.lhso)) {
				rType = typeCheckRef(ctx, loc, ast->op.rhso, NULL, ATTR_stat, raise);
			} else {
				rType = typeCheckRef(ctx, loc, ast->op.rhso, NULL, KIND_var, 0);
				if (rType == NULL) {
					rType = typeCheckRef(ctx, loc, ast->op.rhso, NULL, 0, raise);
				}
			}

			if (!lType || !rType || !loc) {
				dbgTraceAst(ast);
				return NULL;
			}
			ast->op.lhso = castTo(ctx, ast->op.lhso, lType);
			ast->op.rhso = castTo(ctx, ast->op.rhso, rType);
			ast->type = rType;
			return rType;

		case OPER_idx: {
			if (ast->op.lhso != NULL) {
				lType = typeCheck(ctx, loc, ast->op.lhso, raise);
			}
			if (ast->op.rhso != NULL) {
				rType = typeCheck(ctx, NULL, ast->op.rhso, raise);
			}

			if (!lType || !rType) {
				dbgTraceAst(ast);
				return NULL;
			}

			// an enumeration is an array of its values: `Enum[i]`, `Enum[start ... end]`
			symn enm = isTypeExpr(ast->op.lhso) ? linkOf(ast->op.lhso, 1) : NULL;
			if (enm != NULL && isEnumType(enm) && isArrayType(rType) && rType->type == ctx->type_chr) {
				// an enumeration is a dictionary of its values: `Enum["name"]`
				return typeCheckEnumName(ctx, loc, ast, enm, raise);
			}
			symn values = enumValues(enm);
			if (values != NULL) {
				astn array = lnkNode(ctx, values);
				array->file = ast->op.lhso->file;
				array->line = ast->op.lhso->line;
				ast->op.lhso = array;
				lType = values->type;
			}

			if (ast->op.rhso && ast->op.rhso->kind == PNCT_dot3) {
				if (!isArrayType(lType)) {
					dbgTraceAst(ast);
					return NULL;
				}
				type = lType;
			} else {
				type = lType->type;
				if (values != NULL && isEnumReference(enm)) {
					// the value of a record enumeration is a reference to the element: `(Enum)(.values[i])`
					astn element = opNode(ctx, type, OPER_idx, ast->op.lhso, ast->op.rhso);
					element->file = ast->file;
					element->line = ast->line;
					ast->kind = OPER_fnc;
					ast->op.lhso = NULL;
					ast->op.rhso = element;
					type = enm;
				}
				else if (values != NULL) {
					type = enm;
				}
			}

			// base type of array;
			ast->type = type;
			return type;
		}

		case PNCT_dot3:		// '...'
			if (ast->op.lhso != NULL) {
				// binary use: slice range `a[start ... end]`
				lType = typeCheck(ctx, loc, ast->op.lhso, raise);
				rType = typeCheck(ctx, loc, ast->op.rhso, raise);
				if (!lType || !rType) {
					dbgTraceAst(ast);
					return NULL;
				}
				if ((type = promote(ctx, lType, rType)) == NULL) {
					error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
				}
				ast->op.lhso = castTo(ctx, ast->op.lhso, type);
				ast->op.rhso = castTo(ctx, ast->op.rhso, type);
				ast->type = type;
				return type;
			}
			// fall through
		case OPER_adr:		// '&'
		case OPER_pls:		// '+'
		case OPER_mns:		// '-'
		case OPER_cmt:		// '~'
			rType = typeCheck(ctx, loc, ast->op.rhso, raise);
			if (!rType) {
				dbgTraceAst(ast);
				return NULL;
			}

			tag = tagNode(ctx, token_tbl[ast->kind].op);
			arg = ast->op.rhso;
			type = typeCheckRef(ctx, NULL, tag, arg, 0, 0);
			if (type != NULL) {
				ast->kind = OPER_fnc;
				ast->type = type;
				ast->op.lhso = tag;
				ast->op.rhso = arg;
				return type;
			}
			recycle(ctx, tag);

			if (ast->kind == OPER_adr || ast->kind == PNCT_dot3) {
				if ((type = promote(NULL, NULL, rType)) == NULL) {
					error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
				}
			} else {
				if ((type = promote(ctx, NULL, rType)) == NULL) {
					error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
				}
			}
			ast->op.rhso = castTo(ctx, ast->op.rhso, type);
			ast->type = type;
			return type;

		case OPER_not:		// '!'
			rType = typeCheck(ctx, loc, ast->op.rhso, raise);

			if (!rType) {
				dbgTraceAst(ast);
				return NULL;
			}
			type = ctx->type_bol;
			ast->op.rhso = castTo(ctx, ast->op.rhso, type);
			ast->type = type;
			return type;

		case OPER_add:		// '+'
		case OPER_sub:		// '-'
		case OPER_mul:		// '*'
		case OPER_div:		// '/'
		case OPER_mod:		// '%'
			lType = typeCheck(ctx, loc, ast->op.lhso, raise);
			rType = typeCheck(ctx, loc, ast->op.rhso, raise);
			if (lType == NULL || rType == NULL) {
				dbgTraceAst(ast);
				return NULL;
			}

			tag = tagNode(ctx, token_tbl[ast->kind].op);
			arg = argNode(ctx, ast->op.lhso, ast->op.rhso);
			type = typeCheckRef(ctx, NULL, tag, arg, 0, 0);
			if (type != NULL) {
				ast->kind = OPER_fnc;
				ast->type = type;
				ast->op.lhso = tag;
				ast->op.rhso = arg;
				return type;
			}
			recycle(ctx, tag);
			recycle(ctx, arg);

			if ((type = promote(ctx, lType, rType)) == NULL) {
				error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
			}
			ast->op.lhso = castTo(ctx, ast->op.lhso, type);
			ast->op.rhso = castTo(ctx, ast->op.rhso, type);
			ast->type = type;
			return type;

		case OPER_shl:		// '>>'
		case OPER_shr:		// '<<'
			lType = typeCheck(ctx, loc, ast->op.lhso, raise);
			rType = typeCheck(ctx, loc, ast->op.rhso, raise);
			if (lType == NULL || rType == NULL) {
				dbgTraceAst(ast);
				return NULL;
			}

			tag = tagNode(ctx, token_tbl[ast->kind].op);
			arg = argNode(ctx, ast->op.lhso, ast->op.rhso);
			type = typeCheckRef(ctx, NULL, tag, arg, 0, 0);
			if (type != NULL) {
				ast->kind = OPER_fnc;
				ast->type = type;
				ast->op.lhso = tag;
				ast->op.rhso = arg;
				return type;
			}
			recycle(ctx, tag);
			recycle(ctx, arg);

			if ((type = promote(ctx, lType, rType)) == NULL) {
				error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
			}
			ast->op.lhso = castTo(ctx, ast->op.lhso, type);
			ast->op.rhso = castTo(ctx, ast->op.rhso, ctx->type_i32);

			if (type != NULL) {
				switch (refCast(type)) {
					default:
						error(ctx->rt, ast->file, ast->line, ERR_INVALID_OPERATOR, ast, lType, rType);
						break;

					case CAST_i32:
					case CAST_i64:

					case CAST_u32:
					case CAST_u64:
						break;
				}
			}
			ast->type = type;
			return type;

		case OPER_and:		// '&'
		case OPER_ior:		// '|'
		case OPER_xor:		// '^'
			lType = typeCheck(ctx, loc, ast->op.lhso, raise);
			rType = typeCheck(ctx, loc, ast->op.rhso, raise);
			if (lType == NULL || rType == NULL) {
				dbgTraceAst(ast);
				return NULL;
			}

			tag = tagNode(ctx, token_tbl[ast->kind].op);
			arg = argNode(ctx, ast->op.lhso, ast->op.rhso);
			type = typeCheckRef(ctx, NULL, tag, arg, 0, 0);
			if (type != NULL) {
				ast->kind = OPER_fnc;
				ast->type = type;
				ast->op.lhso = tag;
				ast->op.rhso = arg;
				return type;
			}
			recycle(ctx, tag);
			recycle(ctx, arg);

			if ((type = promote(ctx, lType, rType)) == NULL) {
				error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
			}
			ast->op.lhso = castTo(ctx, ast->op.lhso, type);
			ast->op.rhso = castTo(ctx, ast->op.rhso, type);

			if (type != NULL) {
				switch (refCast(type)) {
					default:
						error(ctx->rt, ast->file, ast->line, ERR_INVALID_OPERATOR, ast, lType, rType);
						break;

					case CAST_bit:

					case CAST_i32:
					case CAST_i64:

					case CAST_u32:
					case CAST_u64:
						break;
				}
			}
			ast->type = type;
			return type;

		case OPER_ceq:		// '=='
		case OPER_cne:		// '!='
		case OPER_clt:		// '<'
		case OPER_cle:		// '<='
		case OPER_cgt:		// '>'
		case OPER_cge:		// '>='
			lType = typeCheck(ctx, loc, ast->op.lhso, raise);
			rType = typeCheck(ctx, loc, ast->op.rhso, raise);
			if (lType == NULL || rType == NULL) {
				dbgTraceAst(ast);
				return NULL;
			}

			if ((ast->kind == OPER_ceq || ast->kind == OPER_cne) && isOptionalValueNull(ctx, ast->op.lhso, ast->op.rhso)) {
				// optional reference to a value compared with null: `value? != null`
				ast->op.lhso = castTo(ctx, ast->op.lhso, ctx->type_ptr);
				ast->op.rhso = castTo(ctx, ast->op.rhso, ctx->type_ptr);
				ast->type = ctx->type_bol;
				return ast->type;
			}

			tag = tagNode(ctx, token_tbl[ast->kind].op);
			arg = argNode(ctx, ast->op.lhso, ast->op.rhso);
			type = typeCheckRef(ctx, NULL, tag, arg, 0, 0);
			if (type != NULL) {
				ast->kind = OPER_fnc;
				ast->type = type;
				ast->op.lhso = tag;
				ast->op.rhso = arg;
				return type;
			}
			recycle(ctx, tag);
			recycle(ctx, arg);

			if ((type = promote(ctx, lType, rType)) == NULL) {
				error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
			}
			ast->op.lhso = castTo(ctx, ast->op.lhso, type);
			ast->op.rhso = castTo(ctx, ast->op.rhso, type);
			type = ctx->type_bol;
			ast->type = type;
			return type;

		case OPER_all:		// '&&'
		case OPER_any:		// '||'
			lType = typeCheck(ctx, loc, ast->op.lhso, raise);
			rType = typeCheck(ctx, loc, ast->op.rhso, raise);

			if (!lType || !rType) {
				dbgTraceAst(ast);
				return NULL;
			}
			type = ctx->type_bol;
			ast->op.lhso = castTo(ctx, ast->op.lhso, type);
			ast->op.rhso = castTo(ctx, ast->op.rhso, type);
			ast->type = type;
			return type;

		case OPER_sel:		// '?:'
			dieif(ast->op.rhso == NULL || ast->op.rhso->kind != OPER_cln, ERR_INTERNAL_ERROR);
			lType = typeCheck(ctx, loc, ast->op.rhso->op.lhso, raise);
			rType = typeCheck(ctx, loc, ast->op.rhso->op.rhso, raise);
			type = typeCheck(ctx, loc, ast->op.lhso, raise);

			if (!lType || !rType || !type) {
				dbgTraceAst(ast);
				return NULL;
			}
			if ((type = promote(ctx, lType, rType)) == NULL) {
				error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
			}
			ast->op.lhso = castTo(ctx, ast->op.lhso, ctx->type_bol);
			ast->op.rhso->op.lhso = castTo(ctx, ast->op.rhso->op.lhso, type);
			ast->op.rhso->op.rhso = castTo(ctx, ast->op.rhso->op.rhso, type);
			ast->op.rhso->type = type;
			ast->type = type;
			return type;

		case OPER_com:	// ','
			lType = typeCheck(ctx, loc, ast->op.lhso, raise);
			rType = typeCheck(ctx, loc, ast->op.rhso, raise);

			if (!lType || !rType) {
				dbgTraceAst(ast);
				return NULL;
			}
			ast->op.lhso = castTo(ctx, ast->op.lhso, lType);
			ast->op.rhso = castTo(ctx, ast->op.rhso, rType);
			type = ctx->type_vid;
			ast->type = type;
			return type;

		// operator set
		case INIT_set:		// ':='
		case ASGN_set:		// ':='
			lType = typeCheck(ctx, loc, ast->op.lhso, raise);
			rType = typeCheck(ctx, NULL, ast->op.rhso, raise);

			if (!lType || !rType) {
				dbgTraceAst(ast);
				return NULL;
			}

			if (!canAssign(ctx, lType, ast->op.rhso, 0)) {
				error(ctx->rt, ast->file, ast->line, ERR_INVALID_VALUE_ASSIGN, lType, ast);
				return NULL;
			}
			// the type of an enum variable is replaced with its base type, check against the variable
			symn lVar = linkOf(ast->op.lhso, 0);
			if (lVar != NULL && lVar->type != NULL && isEnumType(lVar->type) && !canAssign(ctx, lVar, ast->op.rhso, 0)) {
				error(ctx->rt, ast->file, ast->line, ERR_INVALID_VALUE_ASSIGN, lVar->type, ast);
				return NULL;
			}
			if (ast->kind != INIT_set && !isMutableVar(ast->op.lhso)) {
				error(ctx->rt, ast->file, ast->line, ERR_INVALID_CONST_ASSIGN, ast);
			}
			else if (lVar != NULL && isVariable(lVar) && isMutable(lVar) && (ast->kind == INIT_set || isArrayType(lType))
					&& isMutableRefToConst(lVar, ast->op.rhso)) {
				// mutable reference to an immutable value: `{ member: immutable_int }`, `slice = immutable_array;`
				error(ctx->rt, ast->file, ast->line, ERR_INVALID_MUTABLE_REF, ast->op.rhso);
			}
			if (lVar != NULL && isOptional(lVar)) {
				// optional target receives null if the name is not found: `{ value: Enum[name] }`
				astn required = enumLookupRequired(ctx, ast->op.rhso);
				if (required != NULL) {
					required->cInt = 0;
				}
			}

			ast->op.rhso = castTo(ctx, ast->op.rhso, lType);
			ast->type = lType;
			return lType;

		// variable
		case TOKEN_var:
			type = typeCheckRef(ctx, loc, ast, NULL, 0, raise);
			if (type == NULL) {
				dbgTraceAst(ast);
				return NULL;
			}
			if (isEnumType(type) && !isEnumReference(type)) {
				// values of record enumerations are references, keep the enumeration type
				type = type->type;
			}
			ast->type = type;
			return type;
	}

	fatal(ERR_INTERNAL_ERROR": unimplemented: %.t (%T, %T): %t", ast, lType, rType, ast);
	return NULL;
}
