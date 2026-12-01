/**
 * Type system
 * manage type declarations
 * type-check the syntax tree
 */
#ifndef CMPL_TYPE_H
#define CMPL_TYPE_H

#include <cmpl.h>

/**
 * Begin a namespace (static struct) or scope.
 *
 * @param ctx Compiler context.
 * @param name Name of the namespace.
 * @return Defined symbol, null on error (error is logged).
 */
symn ccBegin(ccContext ctx, const char *name);
/**
 * Extend a namespace (static struct) with static members.
 *
 * @param ctx Compiler context.
 * @param sym Namespace to be extended.
 * @return Type if it can be extended.
 */
symn ccExtend(ccContext ctx, symn sym);
/**
 * Close the namespace returned by ccBegin or ccExtend.
 *
 * @param ctx Compiler context.
 * @param sym Namespace to be closed.
 * @note Makes all declared variables static.
*/
symn ccEnd(ccContext ctx, symn sym);

/**
 * Define an integer constant.
 *
 * @param ctx Compiler context.
 * @param name Name of the constant.
 * @param value Value of the constant.
 * @return Defined symbol, null on error.
 */
symn ccDefInt(ccContext ctx, const char *name, int64_t value);
/**
 * Define a floating point constant.
 *
 * @param ctx Compiler context.
 * @param name Name of the constant.
 * @param value Value of the constant.
 * @return Defined symbol, null on error.
 */
symn ccDefFlt(ccContext ctx, const char *name, double value);
/**
 * Define a string constant.
 *
 * @param ctx Compiler context.
 * @param name Name of the constant.
 * @param value Value of the constant.
 * @return Defined symbol, null on error.
 */
symn ccDefStr(ccContext ctx, const char *name, const char *value);

/**
 * Define a variable or reference.
 *
 * @param ctx Compiler context.
 * @param name Name of the variable.
 * @param type Type of the variable.
 * @return Defined symbol, null on error.
 */
symn ccDefVar(ccContext ctx, const char *name, symn type);

/**
 * Define a new type.
 *
 * @param ctx Compiler context.
 * @param name Name of the type.
 * @param size Size of the type.
 * @param refType Value or Reference type.
 * @return Defined symbol, null on error.
 * @see cmplFile/src/file.c
 */
symn ccAddType(ccContext ctx, const char *name, unsigned size, int refType);

/**
 * Define a native function.
 *
 * @param ctx Compiler context.
 * @param call The native c function wrapper.
 * @param proto Prototype of the function.
 * @return Defined symbol, null on error.
 * @usage
	static vmError f64sin(nfcContext ctx) {
		float64_t x = argF64(ctx, 0);       // get first argument
		retF64(ctx, sin(x));                // set the return value
		return noError;                     // do not abort execution
	}
	...
	if (!rt->api.ccAddCall(cc, f64sin, "float64 sin(float64 x)")) {
		// error was reported, terminate by returning error count.
		return rt->errors;
	}
 */
symn ccAddCall(ccContext ctx, vmError call(nfcContext), const char *proto);

/**
 * Compile the given file or text as a unit.
 *
 * @param ctx Compiler context.
 * @param file File name of input.
 * @param line First line of input.
 * @param text If not null, this will be compiled instead of the file.
 * @return Root node of the compilation unit.
 */
astn ccAddUnit(ccContext ctx, const char *file, int line, char *text);

/**
 * Generate bytecode from the compiled syntax tree.
 *
 * @param ctx Compiler context.
 * @param debug Generate debug info.
 * @return error code/count, 0 on success.
 */
int ccGenCode(ccContext ctx, int debug);

/**
 * Look up a symbol by name.
 *
 * @param ctx Compiler context.
 * @param scope Search in the members of this symbol.
 * @param name Name of the symbol to be found.
 * @return The first found symbol.
 */
symn ccLookup(ccContext ctx, symn scope, char *name);

/**
 * The way a value of the given type is passed around, or the way the value of a variable is held:
 *   CAST_ptr: references (ATTR_ref), except objects;
 *   CAST_ptr: pointers, functions, unknown size and fixed size arrays, values of a record enumeration;
 *   CAST_arr: slices; CAST_var: variants; CAST_obj: objects; CAST_val: records, dictionaries;
 *   otherwise the cast of the type.
 */
ccKind refCast(symn sym);

/**
 * The kind of a new symbol: for variables, functions and aliases the cast is the cast of their type,
 * see updateReference; a pointer cast makes them a reference.
 */
static inline ccKind symbolKind(ccKind kind) {
	if ((kind & MASK_kind) != KIND_typ) {
		if ((kind & MASK_cast) == CAST_ptr) {
			kind |= ATTR_ref;
		}
		kind &= ~MASK_cast;
	}
	return kind;
}

/// The kind of a symbol including its cast, as it is printed in the dumps.
static inline ccKind kindOf(symn sym) {
	return (sym->kind & ~MASK_cast) | (isTypename(sym) ? castOf(sym) : refCast(sym));
}

/**
 * Update the cast of a variable, function or alias from its type, then
 * mark the symbol as a reference (ATTR_ref) if it is one by its type:
 *   typename: pointer, function, object, enumeration of records or references.
 *   variable, alias: its type is a reference.
 */
static inline void updateReference(symn sym) {
	if (!isTypename(sym) && sym->type != NULL) {
		// variable, function, alias: the cast of the type
		sym->kind &= ~MASK_cast;
		sym->kind |= sym->type == sym ? CAST_val : castOf(sym->type);
	}
	ccKind cast = isTypename(sym) && !isEnumType(sym) ? castOf(sym) : refCast(sym);
	if (cast == CAST_ptr || cast == CAST_obj) {
		sym->kind |= ATTR_ref;
	}
}

/// Make the variable a reference to a value, or reset it to be a reference only if its type is one.
static inline void setReference(symn variable, int reference) {
	variable->kind &= ~(MASK_cast | ATTR_ref);
	updateReference(variable);
	if (reference) {
		variable->kind |= ATTR_ref;
	}
}

/// Values of an enumeration with a record, object or function base type are references, keeping the enumeration type.
static inline int isEnumReference(symn type) {
	ccKind cast = refCast(type);
	return isEnumType(type) && (cast == CAST_ptr || cast == CAST_obj);
}

/// The signature of the values of an enumeration with a function base type: `enum Easing: float64(float64 t)`.
static inline symn enumSignature(symn type) {
	if (type == NULL || !isEnumType(type) || type->type == NULL) {
		return NULL;
	}
	return type->type->params;
}

/// Check if the symbol is the hidden static array containing the values of an enumeration: `.values`.
int isEnumTable(symn sym);

/// The hidden static array containing the values of an enumeration, in declaration order.
symn enumValues(symn type);

/// The hidden static array containing the names of the values of an enumeration, in declaration order.
symn enumNames(symn type);

/// Check if the parameter collects the remaining arguments of the call: `void print(variant values...)`.
/// The type of the parameter is a slice named `...`, created by the declaration.
int isVariadic(symn param);

/// Offset of the keys of a dictionary inside its data, the keys are stored after the values.
static inline size_t dictKeysOffset(size_t valuesSize) {
	return (valuesSize + 7) & ~(size_t) 7;
}

/// The type of the values of a dictionary type.
symn dictValueType(symn type);

/// The type of the keys of a dictionary type.
symn dictKeyType(symn type);

/// Check if the type is a slice of characters: `string`, `char[]`.
int isStringType(symn type);

/// Create a dictionary type with the given types for values and keys.
symn newDictType(ccContext ctx, symn valueType, symn keyType);

/// The `required` argument of a runtime lookup by name `Enum[name]`, null if the expression is not a lookup.
astn enumLookupRequired(ccContext ctx, astn ast);

/**
 * The value is assigned to an optional target, or compared with null: a failing lookup results null, not an error.
 *   enumeration lookup by name: `Enum value? = Enum[name];`
 *   type cast: `Layout layout? = view.as(Layout);`
 * @return true if the value is a type cast.
 */
int optionalLookup(ccContext ctx, astn value);

static inline size_t refSize(symn sym) {
	switch (refCast(sym)) {
		default:
			return sym->size;

		case CAST_ptr:
		case CAST_obj:
			return sizeof(vmOffs);

		case CAST_arr:
		case CAST_var:
			return 2 * sizeof(vmOffs);
	}
}

/**
 * Check if the given filter excludes the given symbol or not
 *  isFiltered(staticVariable, KIND_var | ATTR_stat) == 0
 *  isFiltered(localVariable, KIND_var | ATTR_stat) != 0
 * @param sym The symbol to be checked
 * @param filter The filter to be applied
 * @return 0 if is not excluded
 */
static inline int isFiltered(symn sym, ccKind filter) {
	ccKind filterStat = filter & ATTR_stat;
	if (filterStat != 0 && (sym->kind & ATTR_stat) != filterStat) {
		return 1;
	}
	ccKind filterKind = filter & MASK_kind;
	if (filterKind != 0 && (sym->kind & MASK_kind) != filterKind) {
		return 1;
	}
	ccKind filterCast = filter & MASK_cast;
	if (filterCast != 0 && castOf(sym) != filterCast) {
		return 1;
	}
	return 0;
}

size_t argsSize(symn function);

/// Allocate a symbol node.
symn newSymn(ccContext ctx, ccKind kind);

/// Enter a new scope.
void enter(ccContext ctx, astn node, symn owner);

/// Leave the current scope.
symn leave(ccContext ctx, ccKind mode, size_t align, size_t baseSize, size_t *size, symn result);

/// Install a new symbol in the current scope (typename, variable, function or alias).
symn install(ccContext ctx, const char *name, ccKind kind, size_t size, symn type, astn init);

/// Look up an identifier.
symn lookup(ccContext ctx, symn sym, astn ast, astn args, ccKind filter, int raise);

/// names of the builtin symbols, to recognize them at runtime
extern const char *const type_name_fun;
extern const char *const type_name_ptr;
extern const char *const type_name_var;

/**
 * Check if a value can be assigned to a symbol.
 * The method is a list of reasons why the assignment can not be done.
 *
 * @param ctx Compiler context, null at runtime (used by reflection).
 * @param variable Variable (or type of the variable) to be assigned to.
 * @param value Value to be assigned.
 * @param mode Strict mode (CAST_ptr): the value is not converted;
 *   ATTR_mut: reject mutable references to immutable values;
 *   ATTR_opt: reject optional values assigned to non-optional references;
 *   ATTR_stat: reject untyped pointers assigned to typed references, except constants like `null`.
 * @return CAST_any if the value can not be assigned, otherwise the way the assignment is done:
 *   CAST_val: by value, the value or the elements of the fixed size array are copied;
 *   CAST_ptr: by reference;
 *   CAST_obj: by reference to an object (reference counted);
 *   CAST_arr: slice, reference and length;
 *   CAST_var: variant, reference and type.
 */
ccKind canAssign(ccContext ctx, symn variable, astn value, int mode);

/**
 * Type Check an expression.
 *
 * @param ctx Compiler context.
 * @param loc Override scope.
 * @param ast Tree to check.
 * @param raise Flag indicating whether to raise an error or be silent.
 * @return Type of expression.
 */
symn typeCheck(ccContext ctx, symn loc, astn ast, int raise);

/// Change the type of the tree node (replace or add implicit cast).
astn castTo(ccContext ctx, astn ast, symn type);

/**
 * @brief Add usage of the symbol.
 * @param sym Symbol typename or variable.
 * @param tag The node of the usage.
 */
void addUsage(symn sym, astn tag);

#endif
