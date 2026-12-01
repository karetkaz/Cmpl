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

/// Check if the builtin symbol has the given name, used at runtime, when the compiler context is not available.
static int isNamed(symn sym, const char *name) {
	return sym->name == name || (sym->name != NULL && strcmp(sym->name, name) == 0);
}

/// Check if the type is the builtin `pointer` type.
static int isPointerType(ccContext ctx, symn type) {
	if (ctx != NULL) {
		return type == ctx->type_ptr;
	}
	// runtime: the compiler context is not available
	return isTypename(type) && castOf(type) == CAST_ptr && isNamed(type, type_name_ptr);
}

/// Check if the type is the builtin `variant` type.
static int isVariantType(ccContext ctx, symn type) {
	if (ctx != NULL) {
		return type == ctx->type_var;
	}
	return isTypename(type) && castOf(type) == CAST_var && isNamed(type, type_name_var);
}

/// Check if the symbol is a function or a reference to a function.
static int isFunctionRef(ccContext ctx, symn sym) {
	if (sym->type == NULL) {
		return 0;
	}
	if (ctx != NULL) {
		return sym->type == ctx->type_fun;
	}
	return isInvokable(sym) && sym->type != sym && isTypename(sym->type) && castOf(sym->type) == CAST_ptr && isNamed(sym->type, type_name_fun);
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

/// The way the assignment is done: by value, by reference, object reference, slice or variant.
static ccKind assignKind(symn variable) {
	ccKind cast = refCast(variable);
	if (isTypename(variable)) {
		if (isFixedSizeArray(variable)) {
			// the elements are copied
			return CAST_val;
		}
		cast = refCast(variable);
	}
	switch (cast) {
		default:
			return CAST_val;

		case CAST_ptr:
		case CAST_obj:
		case CAST_arr:
		case CAST_var:
			return cast;
	}
}

/// Check if the type is the same as base, or it is extending it.
static int isBaseType(symn base, symn type, ccKind varCast) {
	for (symn sym = type; sym != NULL; sym = sym->type) {
		if (sym == base) {
			return 1;
		}
		// TODO: there should be a check if object is in the type hierarchy
		if ((varCast != CAST_ptr && varCast != CAST_obj) || (castOf(sym) != CAST_ptr && castOf(sym) != CAST_obj)) {
			// check base type only if it is a reference type
			break;
		}
		if (isArrayType(sym) || isFunction(sym)) {
			break;
		}
		if (sym == sym->type) {
			// typename is the last type in the chain
			break;
		}
	}
	return 0;
}

/// The type giving the cast of a type: skip the types declared with the same size as their base type.
static symn staticBaseType(symn type) {
	while (type != NULL && isTypename(type) && castOf(type) == CAST_vid) {
		symn base = type->type;
		if (base == NULL || base == type || base->size != type->size) {
			break;
		}
		type = base;
	}
	return type;
}

/// Check if the types are the same, without any conversion of the value.
static int isSameType(symn varType, symn valType) {
	if (varType == valType) {
		return 1;
	}
	if (isEnumType(valType) && valType->type == varType) {
		// value of an enumeration assigned to its base type: `Info info = Enum.value;`
		return 1;
	}
	if (valType->size == varType->size) {
		// one of the types is a static extension over a base type
		symn valBase = staticBaseType(valType);
		symn varBase = staticBaseType(varType);
		if (valBase != NULL && valBase == varBase) {
			return 1;
		}
	}
	return 0;
}

/// Check if the elements of an array can be referenced or copied as the elements of the other one.
static int isSameElement(ccContext ctx, symn varType, symn valType) {
	if (varType == NULL || valType == NULL) {
		return 0;
	}
	if (isArrayType(varType) || isArrayType(valType)) {
		// multi dimensional arrays: the inner dimensions must be the same
		if (!isArrayType(varType) || !isArrayType(valType)) {
			return 0;
		}
		if (isFixedSizeArray(varType) != isFixedSizeArray(valType)) {
			return 0;
		}
		if (isDynamicSizeArray(varType) != isDynamicSizeArray(valType)) {
			return 0;
		}
		if (isAssociativeArray(varType) != isAssociativeArray(valType)) {
			return 0;
		}
		if (isAssociativeArray(varType) && !isSameElement(ctx, dictKeyType(varType), dictKeyType(valType))) {
			return 0;
		}
		if (isFixedSizeArray(varType) && varType->size != valType->size) {
			return 0;
		}
		return isSameElement(ctx, varType->type, valType->type);
	}
	if (refSize(varType) != refSize(valType)) {
		// elements must have the same size: `int32 a[] = int16_array;`
		return 0;
	}
	if (isSameType(varType, valType)) {
		return 1;
	}
	ccKind varCast = castOf(varType);
	if (varCast == CAST_obj) {
		// array of objects referenced as array of base objects: `object a[] = strings;`
		return isBaseType(varType, valType, varCast);
	}
	if (isPointerType(ctx, varType) && isIndirect(valType)) {
		// array of references as array of pointers
		return 1;
	}
	if (!isTypename(valType)) {
		return 0;
	}
	ccKind valCast = castOf(valType);
	switch (varCast) {
		default:
			break;

		case CAST_i32:
		case CAST_u32:
			// integers with the same size: `uint8 a[] = chars;`
			return valCast == CAST_i32 || valCast == CAST_u32;

		case CAST_i64:
		case CAST_u64:
			return valCast == CAST_i64 || valCast == CAST_u64;

		case CAST_bit:
		case CAST_f32:
		case CAST_f64:
			return valCast == varCast;
	}
	return 0;
}

#define reject(__REASON) do { dbgInfo("%?s:%?u: %T := %T(%t): %s", value->file, value->line, variable, valType, value, __REASON); return CAST_any; } while (0)

ccKind refCast(symn sym) {
	if (!isTypename(sym)) {
		// variable, alias: given by the type, fixed size arrays are stored in the variable
		ccKind cast = CAST_any;
		symn type = sym->type;
		if (type == NULL || isFunction(sym)) {
			// a function is the bytecode itself, not a value
			cast = CAST_any;
		}
		else if (type == sym) {
			// a namespace is a variable of its own type
			cast = CAST_val;
		}
		else if (isFixedSizeArray(type)) {
			cast = CAST_val;
		}
		else {
			cast = refCast(type);
		}
		if ((sym->kind & ATTR_ref) != 0 && cast != CAST_obj) {
			// reference: the address of the value
			return CAST_ptr;
		}
		return cast;
	}
	ccKind got = castOf(staticBaseType(sym));
	if (got == CAST_arr && isArrayType(sym)) {
		symn len = sym->fields;
		if (len == NULL || isStatic(len)) {
			// pointer or fixed size array
			return CAST_ptr;
		}
	}
	if (got == CAST_enm && isEnumType(sym)) {
		got = refCast(sym->type);
		if (got == CAST_val) {
			// values of a record enumeration are references to the elements of the values table
			return CAST_ptr;
		}
	}
	return got;
}

ccKind canAssign(ccContext ctx, symn variable, astn value, int mode) {
	if (variable == NULL || value == NULL || value->type == NULL) {
		dieif(!variable, ERR_INTERNAL_ERROR);
		dieif(!value, ERR_INTERNAL_ERROR);
		return CAST_any;
	}

	symn varType = variable->type;
	if (isTypename(variable)) {
		// canAssign(ctx, int32, 0, strict)
		varType = variable;
	}
	if (varType == NULL) {
		dieif(ctx != NULL, ERR_INTERNAL_ERROR);
		return CAST_any;
	}

	//~ what is known about the value
	symn valType = value->type;
	symn valueRef = NULL;   // the referenced variable, function or enumeration member, if any
	switch (value->kind) {
		default:
			break;

		case TOKEN_var:
		case OPER_adr:
		case OPER_dot:
			valueRef = linkOf(value, 0);
			break;
	}
	if (valueRef != NULL && isEnumType(valueRef) && isArrayType(varType) && !isAssociativeArray(varType)) {
		// an enumeration is an array of its values: `int values[] = Enum;`
		symn values = enumValues(valueRef);
		if (values != NULL) {
			valType = values->type;
			valueRef = values;
		}
	}

	// the result of an emit: `inline(...)`
	int isEmit = ctx != NULL && valType == ctx->emit_opc;
	// literal initializer without type: `{...}`
	int isInit = ctx != NULL && valType == ctx->type_vid && value->kind == STMT_beg;
	// literal value: the length of a string is known
	int isLiteral = value->kind == TOKEN_val;
	if (valueRef != NULL && isInline(valueRef) && valueRef->init != NULL && valueRef->init->kind == TOKEN_val) {
		// constant: `inline name = "value";`
		isLiteral = 1;
	}
	// slicing expression, the length is known at runtime only: `array[...length]`
	int isSlice = value->kind == OPER_idx && value->op.rhso != NULL && value->op.rhso->kind == PNCT_dot3;

	ccKind how = assignKind(variable);
	ccKind varCast = refCast(variable);

	//~ mutability: enabled by a flag
	if (mode & ATTR_mut) {
		if (valueRef != NULL && isMutable(variable) && isIndirect(variable) && !isMutable(valueRef) && isVariable(valueRef)) {
			reject("mutable reference to an immutable variable");	// `int a& = immutable_int;`
		}
		if (isMutable(variable) && isVariable(variable) && isMutableRefToConst(variable, value)) {
			reject("mutable reference to immutable elements or members");	// `int a[] = immutable_array;`, `int a& = immutable.member;`
		}
		if (valueRef == NULL && !isEmit && isMutable(variable) && isIndirect(variable) && !isObjectType(variable->type) && !isArrayType(variable->type) && !isPointerType(ctx, valType) && valType != variable->type) {
			reject("mutable reference to a value which is not a variable");	// `int a& = 3 + 5;`
		}
		mode &= ~ATTR_mut;
	}

	//~ optionality: enabled by a flag
	if (mode & ATTR_opt) {
		if (valueRef != NULL && !isTypename(valueRef) && !isOptional(variable) && isIndirect(variable) && isOptionalVar(value)) {
			reject("optional value assigned to a non-optional reference");	// `int a& = optional;`
		}
		mode &= ~ATTR_opt;
	}

	//~ typed: untyped pointers are rejected, enabled by a flag
	int typed = (mode & ATTR_stat) != 0;
	mode &= ~ATTR_stat;

	// strict mode: the value is not converted; references are always strict
	int strict = mode != 0;
	int strictEmit = strict;
	if (varType != variable && (varCast == CAST_ptr || varCast == CAST_obj)) {
		strict = 1;
	}

	//~ exception: result of an emit, only the size must match (checked at code generation)
	if (isEmit) {
		// vec4f x = inline(f32(0), f32(1), f32(2), f32(0));
		// Enum e = inline(int32(1));
		// float64 x& = inline(pointer(reference));
		if (strictEmit && !isEnumType(varType)) {
			reject("result of emit can not be referenced");
		}
		return how;
	}

	//~ exception: constant pointers can be assigned to any reference; `null` is an optional constant pointer
	// other pointers are not typed, the conversion must be explicit: `float64 x& = inline(pointer(reference));`
	if (isPointerType(ctx, valType) && (isLiteral || !typed)) {
		if (isEnumType(varType)) {
			if (!isOptional(variable) || !isIndirect(variable)) {
				reject("pointer assigned to a non-optional enumeration");	// `Enum value? = null;`
			}
			return CAST_ptr;
		}
		if (isIndirect(variable) || isUnknownSizeArray(varType) || isFunctionRef(ctx, variable) || castOf(varType) == CAST_obj) {
			return how;
		}
		if ((isDynamicSizeArray(varType) || isAssociativeArray(varType)) && isLiteral) {
			// the length of the slice is known only for constants: `int a[] = null;`
			// an empty dictionary: `int a[string] = null;`
			return how;
		}
		if (!strict && isTypename(variable) && castOf(varType) == CAST_val) {
			// only the type of the variable is known, it might be a reference to a record: `record.reference = null;`
			return how;
		}
	}

	//~ exception: variants are not typed, can be assigned to any reference
	if ((isIndirect(variable) || isUnknownSizeArray(varType)) && !isEnumType(varType) && isVariantType(ctx, valType)) {
		// FIXME: the type of the referenced value is not checked: `float64 x& = variant_of_int;`
		return how;
	}

	//~ functions: the signature must be the same
	if (isFunctionRef(ctx, variable)) {
		if (valueRef == NULL || (!isFunctionRef(ctx, valueRef) && enumSignature(valueRef->type) == NULL)) {
			reject("function expected");
		}
		if (valType != varType && enumSignature(valueRef->type) == NULL) {
			reject("function expected");
		}

		// the first parameter is the result
		symn arg1 = variable->params;
		symn arg2 = valueRef->params;
		while (arg1 != NULL && arg2 != NULL) {
			if (!isIndirect(arg1) != !isIndirect(arg2)) {
				reject("parameter passed differently: by value or by reference");
			}
			if (isOptional(arg1) && !isOptional(arg2)) {
				reject("optional parameter is not optional");
			}
			struct astNode arg = {0};
			arg.kind = TOKEN_var;
			arg.type = arg2->type;
			arg.file = value->file;
			arg.line = value->line;
			arg.id.link = arg2;
			arg.id.name = ".generated token";
			if (!canAssign(ctx, arg1, &arg, ATTR_mut | CAST_ptr)) {
				reject("parameter type is different");
			}
			arg1 = arg1->next;
			arg2 = arg2->next;
		}
		if (arg1 != NULL || arg2 != NULL) {
			reject("number of parameters is different");
		}
		// function is assigned by reference
		return CAST_ptr;
	}

	//~ enumerations: only values of the enumeration
	if (isEnumType(varType)) {
		// Enum eVal = Enum.value;
		// Enum eVar = eVal;
		if (valueRef != NULL) {
			if (varType != valueRef->type && varType != valueRef->owner) {
				reject("not a value of the enumeration");
			}
			if (varType == valueRef->type) {
				// value type might be the base type of the enum.
				valType = valueRef->type;
			}
		}
		if (varType != valType) {
			reject("not a value of the enumeration");
		}
		return how;
	}

	//~ exception: literal initializer, the members are checked when it is expanded
	if (isInit) {
		// Complex x = {re: 2, im: 0};
		if (strict) {
			reject("literal initializer can not be referenced");
		}
		return how;
	}

	//~ dictionaries: the type of the values and keys must match
	if (isAssociativeArray(varType)) {
		symn values = dictValueType(varType);
		symn keys = dictKeyType(varType);
		if (valueRef != NULL && isEnumType(valueRef)) {
			// an enumeration is a dictionary of its values: `int values[string] = Enum;`
			symn table = enumValues(valueRef);
			if (table == NULL || enumNames(valueRef) == NULL) {
				reject("enumeration without values");
			}
			if (!isStringType(keys)) {
				reject("the keys of an enumeration are strings");	// `int a[int] = Enum;`
			}
			if (!isSameElement(ctx, values, table->type->type)) {
				reject("type of the values is not the base type of the enumeration");
			}
			return how;
		}
		if (!isAssociativeArray(valType)) {
			reject("dictionary expected");	// `int a[string] = 3;`
		}
		if (!isSameElement(ctx, values, dictValueType(valType))) {
			reject("type of the dictionary values is different");
		}
		if (!isSameElement(ctx, keys, dictKeyType(valType))) {
			reject("type of the dictionary keys is different");
		}
		return how;
	}
	if (isAssociativeArray(valType) && isDynamicSizeArray(varType) && isSameElement(ctx, varType->type, dictValueType(valType))) {
		// a dictionary is a slice of its values: `int values[] = dictionary;`
		return how;
	}

	//~ arrays: the type of the elements and the length must match
	if (isArrayType(varType)) {
		if (!isArrayType(valType) || !isSameElement(ctx, varType->type, valType->type)) {
			if (!strict && isVariadic(variable) && varType->type != NULL) {
				// one of the variable arguments: `void print(variant values...)`
				if (!canAssign(ctx, varType->type, value, mode)) {
					reject("invalid variable argument");
				}
				return how;
			}
			if (!isArrayType(valType)) {
				reject("array expected");	// `int a[] = 3;`
			}
			reject("type of the array elements is different");	// `int32 a[] = float32_array;`
		}
		if (isFixedSizeArray(varType) && isUnknownSizeArray(valType) && isIndirect(variable) && !isSlice) {
			// unchecked: pointer to the elements passed by reference: `void fill(int values[4]); fill(pointer_array);`
		}
		else if (isFixedSizeArray(varType)) {
			if (!isFixedSizeArray(valType) || isSlice) {
				reject("length of the array is not known at compile time");	// `int a[4] = slice;`
			}
			if (varType->size != valType->size) {
				reject("length of the arrays is different");	// `int a[4] = int_array_3;`
			}
		}
		else if (isDynamicSizeArray(varType)) {
			if (isUnknownSizeArray(valType) && !isLiteral && !isSlice) {
				reject("length of the array is not known");	// `int a[] = pointer_array;`
			}
		}
		return how;
	}

	//~ pointers and variants: any variable can be referenced
	if (isPointerType(ctx, varType) || isVariantType(ctx, varType)) {
		// pointer x = value;
		// variant x = value;
		if (valueRef != NULL || ctx == NULL) {
			// at runtime every value is referenced
			return how;
		}
	}

	//~ objects: the type of the value must extend the type of the variable
	if (castOf(varType) == CAST_obj) {
		symn objType = valType;
		if (isEnumType(objType) && isObjectType(objType->type)) {
			// value of an object enumeration assigned to one of its base types: `object obj = Enum.value;`
			objType = objType->type;
		}
		if (isBaseType(varType, objType, varCast)) {
			return how;
		}
	}

	//~ other types: must be the same, or promoted when it is allowed
	if (isSameType(varType, valType)) {
		return how;
	}
	if (strict) {
		reject("type of the value is different");
	}
	if (promote(ctx, varType, valType) == NULL) {
		// TODO: remove promotion, check implicit casts: `inline float32?(int32 value) = ...`
		reject("value can not be converted");
	}
	return how;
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
				if (ast->op.lhso->kind != TOKEN_var || ast->op.lhso->id.link == NULL) {
					return NULL;
				}
				symn lookup = ast->op.lhso->id.link;
				if (lookup != ctx->libc_map_str && lookup != ctx->libc_map_int) {
					return NULL;
				}
				// the last argument
				ast = ast->op.rhso;
				return ast != NULL && ast->kind == OPER_com ? ast->op.rhso : NULL;
		}
	}
	return NULL;
}

int optionalLookup(ccContext ctx, astn value) {
	astn required = enumLookupRequired(ctx, value);
	if (required != NULL) {
		// optional target receives null if the name is not found: `Enum value? = Enum[name];`
		required->cInt = 0;
		return 0;
	}
	while (value != NULL && value->kind == OPER_fnc && value->op.lhso == NULL) {
		// parenthesised expression or cast
		value = value->op.rhso;
	}
	if (value == NULL || value->kind != OPER_fnc) {
		return 0;
	}
	astn ref = value->op.lhso;
	while (ref != NULL && ref->kind == OPER_dot) {
		ref = ref->op.rhso;
	}
	if (ref == NULL || ref->kind != TOKEN_var || ref->id.link == NULL) {
		return 0;
	}
	if (ref->id.link == ctx->libc_obj_as_opt || ref->id.link == ctx->libc_var_as_opt) {
		return 1;
	}
	// optional target receives null if the cast fails: `Layout layout? = view.as(Layout);`
	symn optional = NULL;
	if (ref->id.link == ctx->libc_obj_as) {
		optional = ctx->libc_obj_as_opt;
	}
	else if (ref->id.link == ctx->libc_var_as) {
		optional = ctx->libc_var_as_opt;
	}
	if (optional != NULL) {
		ref->id.link = optional;
		addUsage(optional, ref);
		return 1;
	}
	return 0;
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
	if (values == NULL || enumNames(enm) == NULL || ctx->libc_map_str == NULL || !(isDynamicSizeArray(name->type) || isFixedSizeArray(name->type))) {
		if (raise) {
			error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
		}
		return NULL;
	}

	// runtime name: an enumeration is a dictionary of its values, the names are stored after the values:
	// `(base[*])(.dictLookup(Enum, Enum, name, required))[0]`
	astn dict = lnkNode(ctx, enm);
	astn type = lnkNode(ctx, enm);
	astn required = intNode(ctx, 1);
	dict->type = type->type = ctx->type_rec;
	required->type = ctx->type_bol;
	astn args = argNode(ctx, argNode(ctx, argNode(ctx, dict, type), name), required);
	astn call = opNode(ctx, ctx->type_ptr, OPER_fnc, lnkNode(ctx, ctx->libc_map_str), args);
	dict->file = type->file = required->file = call->file = ast->file;
	dict->line = type->line = required->line = call->line = ast->line;

	if (enumSignature(enm) != NULL || isObjectType(values->type->type)) {
		// the value of a function or object enumeration is the reference itself, null if not found: `(Enum)(...)`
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

/** Look up the value of a dictionary by key: `dictionary[key]`.
 * the key is searched at runtime, aborting with index out of bounds if not found,
 *   an optional target receives null instead: `int value? = dictionary[key];`.
 * the result is the element itself, it can be assigned: `((Value[*])(.dictLookup(dictionary, type, key, required)))[0]`
 */
static symn typeCheckDictKey(ccContext ctx, astn ast, symn dict, int raise) {
	astn key = ast->op.rhso;
	symn valueType = dictValueType(dict);
	symn keyType = dictKeyType(dict);
	if (valueType == NULL || keyType == NULL || key == NULL || key->kind == PNCT_dot3) {
		if (raise) {
			error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
		}
		return NULL;
	}

	symn lookup = NULL;
	if (isStringType(keyType)) {
		// the length of the key must be known: literal, slice or fixed size array
		symn type = key->type;
		int isChars = isArrayType(type) && type->type == ctx->type_chr;
		if (isChars && (key->kind == TOKEN_val || isDynamicSizeArray(type) || isFixedSizeArray(type))) {
			lookup = ctx->libc_map_str;
		}
	}
	else {
		symn type = key->type;
		if (isEnumType(keyType)) {
			// only the values of the enumeration
			if (!canAssign(ctx, keyType, key, 0)) {
				type = NULL;
			}
		}
		else if (type != NULL && isEnumType(type)) {
			type = type->type;
		}
		switch (type != NULL && isTypename(type) ? castOf(type) : CAST_any) {
			default:
				break;

			case CAST_bit:
			case CAST_i32:
			case CAST_u32:
			case CAST_i64:
			case CAST_u64:
				lookup = ctx->libc_map_int;
				key = castTo(ctx, key, ctx->type_i64);
				break;
		}
	}
	if (lookup == NULL) {
		if (raise) {
			error(ctx->rt, key->file, key->line, ERR_INVALID_DICT_INDEX, key, keyType);
		}
		return NULL;
	}

	astn type = lnkNode(ctx, dict);
	astn required = intNode(ctx, 1);
	type->type = ctx->type_rec;
	required->type = ctx->type_bol;
	astn args = argNode(ctx, argNode(ctx, argNode(ctx, ast->op.lhso, type), key), required);
	astn call = opNode(ctx, ctx->type_ptr, OPER_fnc, lnkNode(ctx, lookup), args);
	type->file = required->file = call->file = ast->file;
	type->line = required->line = call->line = ast->line;

	// the result is a reference to the element of the values: `value[*]`
	symn reference = newSymn(ctx, ATTR_stat | KIND_typ | CAST_arr);
	reference->offs = vmOffset(ctx->rt, reference);
	reference->size = ctx->type_ptr->size;
	reference->type = valueType;

	ast->op.lhso = castTo(ctx, call, reference);
	ast->op.rhso = intNode(ctx, 0);
	ast->op.rhso->file = ast->file;
	ast->op.rhso->line = ast->line;
	ast->type = valueType;
	return valueType;
}

static symn typeCheckRef(ccContext ctx, symn loc, astn ref, astn args, ccKind filter, astn receiver, int raise) {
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
		// locals and parameters are visible only inside their function:
		// nested functions, generators and members of local records do not capture them
		symn function = ctx->owner;
		while (function != NULL && !isFunction(function) && !isTypename(function)) {
			function = function->owner;
		}

		// first lookup in the current scope
		loc = ctx->symbolStack[ref->id.hash % lengthOf(ctx->symbolStack)];
		sym = lookup(ctx, loc, ref, args, 0, 0);
		if (sym != NULL && isVariable(sym) && !isStatic(sym) && sym->owner != function && sym->owner != NULL && isFunction(sym->owner)) {
			sym = NULL;
		}

		// lookup parameters, fields, etc.
		for (loc = ctx->owner; loc != NULL; loc = loc->owner) {
			if (sym != NULL && sym->nest > loc->nest) {
				// symbol found: scope is higher than this parameter
				break;
			}
			if (isFunction(loc) && loc != function) {
				// parameters of an enclosing function
				continue;
			}
			symn field = lookup(ctx, loc->fields, ref, args, 0, 0);
			if (field != NULL) {
				sym = field;
			}
		}

		if (receiver != NULL && sym != NULL && isVariable(sym) && !isStatic(sym) && sym->owner != NULL && isTypename(sym->owner)) {
			// a member of the enclosing record is not an extension method: `view.onCreate(parent)`
			// it must be looked up in the type of the receiver, as a virtual method
			sym = NULL;
		}
		if (receiver != NULL && sym != NULL && sym->owner != NULL && isTypename(sym->owner) && receiver->type != NULL) {
			// the implementation of a method of the enclosing record is not an extension method,
			// if the receiver has the virtual method, it must be dispatched: `layout.onLayout(&rect)`
			symn method = lookup(ctx, receiver->type->fields, ref, args, KIND_var, 0);
			if (method != NULL && !isStatic(method)) {
				sym = NULL;
			}
		}
	}

	if (sym == NULL) {
		if (raise) {
			if (loc == NULL) {
				loc = ctx->symbolStack[ref->id.hash % lengthOf(ctx->symbolStack)];
			}
			// lookup again to raise the error
			if (lookup(ctx, loc, ref, args, 0, raise) != NULL) {
				// found, but it is a local of an enclosing function
				error(ctx->rt, ref->file, ref->line, ERR_UNDEFINED_DECLARATION, ref);
			}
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
		while (arg != NULL && prm != NULL) {
			// parameter is a value passed by reference: `int a&` / `int a!`
			int refParam = isIndirect(prm) && !isIndirect(prm->type);
			// parameter the function may change: `&` is the call site hint for these
			int mutableRef = isMutable(prm) && !isVariadic(prm)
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
				if (arg != receiver) {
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

			if (isVariadic(prm)) {
				arg = arg->next;
				continue;
			}
			arg = arg->next;
			prm = prm->next;
		}
		if (prm && isVariadic(prm)) {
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
			if (sym == ctx->libc_obj_as || sym == ctx->libc_var_as || sym == ctx->libc_obj_as_opt || sym == ctx->libc_var_as_opt) {
				// resulting type is the type given as the last argument: `Layout layout = view.as(Layout);`
				// TODO: replace with static parameters: `T as(object this, static typename T)`
				astn type = args->kind == OPER_com ? args->op.rhso : NULL;
				symn result = type != NULL && isTypeExpr(type) ? linkOf(type, 1) : NULL;
				if (result != NULL && isTypename(result) && result != ctx->type_fun) {
					return result;
				}
				// the type is known only at runtime: `pointer value = view.as(type);`
				// or the signature of the function is not known: `void callback() = data.as(function);`
			}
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
					type = typeCheckRef(ctx, loc, ref->op.rhso, args, KIND_var, NULL, 0);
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
					type = typeCheckRef(ctx, NULL, ref, args, 0, argThis, 0);
					if (type != NULL) {
						ast->op.lhso = ref;
						ast->op.rhso = args;
						dbgInfo("extension function: %t", ast);
						return ast->type = type;
					}

					// 3. search for virtual method: a.add(a, b)
					// 4. search for static method: T.add(a, b)
					type = typeCheckRef(ctx, loc, ref, args, 0, argThis, raise);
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
				type = typeCheckRef(ctx, loc, ref, args, ATTR_stat, NULL, raise);
			} else {
				type = typeCheckRef(ctx, loc, ref, args, 0, NULL, raise);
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
				rType = typeCheckRef(ctx, loc, ast->op.rhso, NULL, ATTR_stat, NULL, raise);
			} else {
				rType = typeCheckRef(ctx, loc, ast->op.rhso, NULL, KIND_var, NULL, 0);
				if (rType == NULL) {
					rType = typeCheckRef(ctx, loc, ast->op.rhso, NULL, 0, NULL, raise);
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

			if (isAssociativeArray(lType) && !isTypeExpr(ast->op.lhso)) {
				// value of the dictionary: `dictionary[key]`
				return typeCheckDictKey(ctx, ast, lType, raise);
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
			type = typeCheckRef(ctx, NULL, tag, arg, 0, NULL, 0);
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
			type = typeCheckRef(ctx, NULL, tag, arg, 0, NULL, 0);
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
			type = typeCheckRef(ctx, NULL, tag, arg, 0, NULL, 0);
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
			type = typeCheckRef(ctx, NULL, tag, arg, 0, NULL, 0);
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

			if (ast->kind == OPER_ceq || ast->kind == OPER_cne) {
				// compared with null, a failing lookup results null: `view.as(Layout) != null`
				int isCast = 0;
				if (linkOf(ast->op.rhso, 0) == ctx->null_ref) {
					isCast = optionalLookup(ctx, ast->op.lhso);
				}
				else if (linkOf(ast->op.lhso, 0) == ctx->null_ref) {
					isCast = optionalLookup(ctx, ast->op.rhso);
				}
				if (isCast) {
					// the result of the cast is a reference, compared as a pointer
					ast->op.lhso = castTo(ctx, ast->op.lhso, ctx->type_ptr);
					ast->op.rhso = castTo(ctx, ast->op.rhso, ctx->type_ptr);
					ast->type = ctx->type_bol;
					return ast->type;
				}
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
			type = typeCheckRef(ctx, NULL, tag, arg, 0, NULL, 0);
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
			if (!canAssign(ctx, lType, ast->op.rhso, ATTR_stat)) {
				// reference = pointer;
				raise(ctx->rt, raiseWInit, ast->file, ast->line, WARN_UNTYPED_POINTER, ast->op.rhso, lType);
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
			if (lVar != NULL && isOptional(lVar) && !isArrayType(lType)) {
				// optional target receives null if the name is not found: `{ value: Enum[name] }`
				optionalLookup(ctx, ast->op.rhso);
			}

			ast->op.rhso = castTo(ctx, ast->op.rhso, lType);
			ast->type = lType;
			return lType;

		// variable
		case TOKEN_var:
			type = typeCheckRef(ctx, loc, ast, NULL, 0, NULL, raise);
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
