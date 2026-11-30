#include "type.h"
#include "tree.h"
#include "code.h"
#include "debuger.h"
#include "printer.h"
#include "compiler.h"

#include <stdarg.h>

const char *const type_doc_builtin = "@builtin";
const char *const type_fmt_signed32 = "%d";
const char *const type_fmt_signed64 = "%D";
const char *const type_fmt_unsigned32 = "%u";
const char *const type_fmt_unsigned64 = "%U";
const char *const type_fmt_float32 = "%f";
const char *const type_fmt_float64 = "%F";
const char *const type_fmt_character = "%c";
const char *const type_fmt_string = "%s";
const char *const type_fmt_typename = "<%T>";
const char type_fmt_string_chr = '\"';
const char type_fmt_character_chr = '\'';

const char *const type_name_vid = "void";
const char *const type_name_bol = "bool";
const char *const type_name_chr = "char";
const char *const type_name_i08 = "int8";
const char *const type_name_i16 = "int16";
const char *const type_name_i32 = "int32";
const char *const type_name_i64 = "int64";
const char *const type_name_u08 = "uint8";
const char *const type_name_u16 = "uint16";
const char *const type_name_u32 = "uint32";
const char *const type_name_u64 = "uint64";
const char *const type_name_f32 = "float32";
const char *const type_name_f64 = "float64";
const char *const type_name_typ = "typename";
const char *const type_name_fun = "function";
const char *const type_name_ptr = "pointer";
const char *const type_name_var = "variant";
const char *const type_name_obj = "object";
const char *const type_name_str = ".cstr";

const char *const tag_enum_values = ".values";
const char *const tag_enum_names = ".names";
const char *const type_name_map = ".dict";
const char *const tag_dict_values = ".dict.values";
const char *const tag_dict_keys = ".dict.keys";
const char *const tag_dict_lookup = ".dictLookup";
const char *const tag_dict_lookup_int = ".dictLookupInt";
const char *const var_name_null = "null";

// temporary / inaccessible variables
const char *const tag_name_result = ".result";
const char *const tag_name_main = ".main";
const char *const tag_name_type = ".type"; // object type hidden field / for debugging only
const char *const tag_name_temp = "._";


const char *const pluginLibImport = "cmplUnit";
const char *const pluginLibInstall = "cmplInit";
const char *const pluginLibDestroy = "cmplClose";

/// Private native function for reflection.
// return type for file and name will be converted to string
static const char *const type_get_file = "pointer file(typename type)";
static const char *const type_get_line = "int32 line(typename type)";
static const char *const type_get_name = "pointer name(typename type)";
static const char *const type_get_base = "typename base(typename type)";
static const char *const type_ref_size = "int refSize!(typename type)";

static const char *const type_get_is_ind = "bool isIndirect(typename type)";
static const char *const type_get_is_opt = "bool isOptional(typename type)";
static const char *const type_get_is_mut = "bool isMutable(typename type)";
static const char *const type_get_lookup = "typename lookup(variant variable!)";
static const char *const type_get_fields = "typename fields(typename type)";
static const char *const type_get_field = "typename field(typename type, char name![*])";
static const char *const type_get_next = "typename next(typename type)";
static const char *const type_can_assign = "bool canAssign(typename variable, variant value, int32 mode)";
static vmError typenameReflect(nfcContext ctx) {
	if (ctx->proto == type_can_assign) {
		rtContext rt = ctx->rt;
		int mode = argI32(ctx, 0);
		vmValue *var = getArg(ctx, vm_stk_align);
		symn variable = vmPointer(rt, argRef(ctx, vm_stk_align + 2 * vm_ref_size));
		if (variable == NULL) {
			return nativeCallError;
		}

		// describe the value as a variable, the syntax tree is not available at runtime
		struct astNode value = {0};
		value.kind = TOKEN_var;
		value.type = vmPointer(rt, var->type);
		value.id.name = ".generated token";
		if (var->ref != 0) {
			// the value is known only if it is a global variable
			symn link = rtLookup(rt, var->ref, KIND_var);
			if (link != NULL && link->type == value.type) {
				value.id.link = link;
			}
		}
		else {
			// the `null` value
			for (symn sym = rt->main->fields; sym != NULL; sym = sym->global) {
				if (isInline(sym) && castOf(sym) == CAST_ptr && sym->name != NULL && strcmp(sym->name, var_name_null) == 0) {
					value.type = sym->type;
					value.id.link = sym;
					break;
				}
			}
		}
		if (value.type == NULL) {
			return nativeCallError;
		}
		// the compiler context is not available at runtime
		mode &= ATTR_mut | ATTR_opt | MASK_cast;
		retI32(ctx, canAssign(NULL, variable, &value, mode) != CAST_any);
		return noError;
	}

	if (ctx->proto == type_get_field) {
		symn sym = rtLookup(ctx->rt, argRef(ctx, vm_ref_size), 0);
		char *name = vmPointer(ctx->rt, argRef(ctx, 0));
		if (sym == NULL || name == NULL) {
			return nativeCallError;
		}

		for (symn fld = sym->fields; fld != NULL; fld = fld->next) {
			if (strcmp(name, fld->name) == 0) {
				retRef(ctx, vmOffset(ctx->rt, fld));
				return noError;
			}
		}

		retRef(ctx, 0);
		return noError;
	}

	if (ctx->proto == type_get_lookup) {
		vmValue *variant = getArg(ctx, 0);
		symn sym = rtLookup(ctx->rt, variant->ref, 0);
		retRef(ctx, vmOffset(ctx->rt, sym));
		return noError;
	}

	size_t symOffs = argRef(ctx, 0);
	if (ctx->proto == type_get_fields) {
		if (symOffs == 0) {
			symn sym = ctx->rt->main;
			retRef(ctx, vmOffset(ctx->rt, sym->fields));
		} else {
			symn sym = rtLookup(ctx->rt, symOffs, 0);
			retRef(ctx, vmOffset(ctx->rt, sym->fields));
		}
		return noError;
	}

	if (symOffs == 0) {
		// null has no next
		return nativeCallError;
	}
	symn sym = vmPointer(ctx->rt, symOffs);

	if (ctx->proto == type_get_is_ind) {
		retI32(ctx, isIndirect(sym) != 0);
		return noError;
	}

	if (ctx->proto == type_get_is_opt) {
		retI32(ctx, isOptional(sym) != 0);
		return noError;
	}

	if (ctx->proto == type_get_is_mut) {
		retI32(ctx, isMutable(sym) != 0);
		return noError;
	}

	if (ctx->proto == type_get_next) {
		retRef(ctx, vmOffset(ctx->rt, sym->next));
		return noError;
	}

	if (ctx->proto == type_get_file) {
		retRef(ctx, vmOffset(ctx->rt, sym->file));
		return noError;
	}
	if (ctx->proto == type_get_line) {
		retI32(ctx, sym->line);
		return noError;
	}
	if (ctx->proto == type_get_name) {
		retRef(ctx, vmOffset(ctx->rt, sym->name));
		return noError;
	}
	if (ctx->proto == type_get_base) {
		retRef(ctx, vmOffset(ctx->rt, sym->type));
		return noError;
	}
	if (ctx->proto == type_ref_size) {
		retRef(ctx, refSize(sym));
		return noError;
	}
	return nativeCallError;
}

static const char *const variant_as = "pointer as(variant var, typename type)";
static const char *const variant_as_opt = "pointer asOptional(variant var, typename type)";
static const char *const variant_get_type = "typename type(variant value)";
static const char *const variant_get_data = "pointer data(variant value)";
static vmError variantHelpers(nfcContext ctx) {
	if (ctx->proto == variant_get_type) {
		vmValue *variant = getArg(ctx, 0);
		retRef(ctx, variant->type);
		return noError;
	}
	if (ctx->proto == variant_get_data) {
		vmValue *variant = getArg(ctx, 0);
		retRef(ctx, variant->ref);
		return noError;
	}

	size_t symOffs = argRef(ctx, 0);
	vmValue *varOffs = getArg(ctx, vm_ref_size);

	if (ctx->proto == variant_as || ctx->proto == variant_as_opt) {
		if (varOffs->type == symOffs) {
			retRef(ctx, varOffs->ref);
			return noError;
		}
		if (ctx->proto == variant_as && varOffs->ref != 0) {
			// the value is not of the requested type, and the target is not optional
			return illegalMemoryAccess;
		}
		retRef(ctx, 0);
		return noError;
	}
	return nativeCallError;
}

static const char *const object_create = "pointer create(typename type)";
static const char *const object_init = "pointer init(typename type, pointer memory)";
static const char *const object_destroy = "void destroy(object this)";
static const char *const object_cast = "object as(object this, typename type)";
static const char *const object_cast_opt = "object asOptional(object this, typename type)";
static const char *const object_type = "typename type(object this)";
static vmError objectHelpers(nfcContext ctx) {
	rtContext rt = ctx->rt;
	if (ctx->proto == object_create) {
		size_t offs = argRef(ctx, 0);
		symn sym = rtLookup(rt, offs, KIND_typ);
		if (sym == NULL || sym->offs != offs || !isObjectType(sym)) {
			// invalid type to allocate
			return nativeCallError;
		}
		void *obj = rt->api.alloc(ctx, NULL, sym->size);
		if (obj == NULL) {
			// allocation failed
			return nativeCallError;
		}
		// persist type of object
		*(vmOffs*)obj = vmOffset(rt, sym);
		retRef(ctx, vmOffset(rt, obj));
		return noError;
	}

	if (ctx->proto == object_init) {
		size_t offs = argRef(ctx, 1 * vm_ref_size);
		size_t memory = argRef(ctx, 0 * vm_ref_size);
		symn sym = rtLookup(rt, offs, KIND_typ);
		if (sym == NULL || sym->offs != offs || !isObjectType(sym)) {
			// invalid type to instantiate
			return nativeCallError;
		}
		if (memory < rt->vm.ro) {
			// the instance can not be created in the read only memory
			return illegalMemoryAccess;
		}
		// same as create, except the memory is allocated by the caller
		void *obj = vmPointer(rt, memory);
		memset(obj, 0, sym->size);
		// persist type of object
		*(vmOffs*)obj = vmOffset(rt, sym);
		retRef(ctx, memory);
		return noError;
	}

	if (ctx->proto == object_destroy) {
		size_t offs = argRef(ctx, 0);
		if (offs != 0 && offs < rt->vm.ro) {
			// values of an enumeration can not be destroyed
			return illegalMemoryAccess;
		}
		void *obj = vmPointer(rt, offs);
		rt->api.alloc(ctx, obj, 0);
		return noError;
	}

	if (ctx->proto == object_cast || ctx->proto == object_cast_opt) {
		size_t offs = argRef(ctx, 0 * vm_ref_size);
		symn sym = rtLookup(rt, offs, KIND_typ);
		void *obj = vmPointer(rt, argRef(ctx, 1 * vm_ref_size));
		if (sym == NULL || sym->offs != offs || !isObjectType(sym)) {
			// invalid type to cast as
			return nativeCallError;
		}
		if (obj == NULL) {
			// null is null, type does not matter
			retRef(ctx, vmOffset(rt, obj));
			return noError;
		}
		symn type = vmPointer(rt, *(vmOffs*)obj);
		while (type != NULL) {
			if (type == type->type) {
				if (ctx->proto == object_cast) {
					// the object is not an instance of the requested type, and the target is not optional
					return illegalMemoryAccess;
				}
				obj = NULL;
				break;
			}
			if (sym == type) {
				break;
			}
			type = type->type;
		}
		retRef(ctx, vmOffset(rt, obj));
		return noError;
	}

	if (ctx->proto == object_type) {
		void *obj = vmPointer(rt, argRef(ctx, 0));
		if (obj == NULL) {
			retRef(ctx, 0);	// TODO: this should return object
			// invalid type to cast as
			return noError;
		}
		symn type = vmPointer(rt, *(vmOffs*)obj);
		retRef(ctx, vmOffset(rt, type));
		return noError;
	}

	return nativeCallError;
}

static void raiseStd(rtContext ctx, raiseLevel level, const char *file, int line, struct nfcArgArr details, const char *msg, ...) {
	va_list vaList;
	va_start(vaList, msg);
	print_log(ctx, level, file, line, details, msg, vaList);
	va_end(vaList);
}

static const char *const sys_raise = "void raise(char file[*], int32 line, int32 level, int32 trace, char message[*], variant details...)";
static vmError sysRaise(nfcContext ctx) {
	rtContext rt = ctx->rt;
	struct nfcArgs al = rt->api.nfcArgs(ctx);
	const char *file = rt->api.nextArg(&al)->ref;
	const int line = rt->api.nextArg(&al)->i32;
	int logLevel = rt->api.nextArg(&al)->i32;
	const int maxTrace = rt->api.nextArg(&al)->i32;
	const char *message = rt->api.nextArg(&al)->ref;
	struct nfcArgArr details = rt->api.nextArg(&al)->arr;

	ccContext cc = rt->cc;
	if (cc != NULL && cc->eval != NULL) {
		// executed by the compiler: `static assert(...)`, report it as the compiler does, without stacktrace
		struct evalContextRec *eval = cc->eval;
		int abortExecution = logLevel == raiseFatal;
		int errors = rt->errors;
		if (!cc->evalStatement) {
			return nativeCallError;
		}
		if (abortExecution) {
			logLevel = raiseError;
		}
		cc->eval = NULL;
		raiseStd(rt, logLevel, file, line, details, "%?s", message);
		cc->eval = eval;
		// errors are restored when the evaluation ends, count them separately
		rt->errors = errors;
		if (logLevel <= raiseError) {
			cc->raised += 1;
		}
		return abortExecution ? nativeCallError : noError;
	}

	// logging is disabled or log level not reached.
	if (rt->logFile == NULL || logLevel > (int)rt->logLevel) {
		return noError;
	}
	
	int abortExecution = 0;
	if (logLevel == raiseFatal) {
		logLevel = raiseError;
		abortExecution = 1;
	}

	if (abortExecution && isChecked(rt)) {
		// do not terminate execution, just show the error
		raiseStd(rt, raiseError, file, line, details, "%?s", message);
	} else {
		raiseStd(rt, logLevel, file, line, details, "%?s", message);
	}

	// print stack trace
	traceCalls(rt, rt->logFile, 1, maxTrace, 0);

	// abort the execution
	if (abortExecution) {
		return nativeCallError;
	}

	return noError;
}

int isEnumTable(symn sym) {
	if (sym == NULL || sym->name == NULL || !isVariable(sym) || !isStatic(sym)) {
		return 0;
	}
	return strcmp(sym->name, tag_enum_values) == 0;
}

static const char *const enm_lookup = "pointer enumLookup(typename type, char name[], bool required)";
static vmError enumLookup(nfcContext ctx) {
	rtContext rt = ctx->rt;
	struct nfcArgs al = rt->api.nfcArgs(ctx);
	symn type = rt->api.nextArg(&al)->ref;
	struct nfcArgArr name = rt->api.nextArg(&al)->arr;
	int required = rt->api.nextArg(&al)->i32 != 0;

	// fields are in declaration order: `.values`, `length`, then the members, the i-th member is `.values[i]`
	symn values = NULL;
	size_t index = 0;
	for (symn field = type != NULL ? type->fields : NULL; field != NULL; field = field->next) {
		if (field->name == NULL) {
			continue;
		}
		if (isEnumTable(field)) {
			values = field;
			continue;
		}
		if ((field->kind & MASK_kind) != KIND_def || field->doc == type_doc_builtin) {
			// not a member of the enumeration
			continue;
		}
		// the name may be a slice without zero terminator
		if (values != NULL && strncmp(field->name, name.ref, name.length) == 0 && field->name[name.length] == 0) {
			symn element = values->type->type;
			size_t size = isFixedSizeArray(element) ? element->size : refSize(element);
			char *value = (char *) vmPointer(rt, values->offs) + index * size;
			if (element->params != NULL || isObjectType(element)) {
				// the value of a function or object enumeration is the reference stored in the table
				retRef(ctx, *(vmOffs *) value);
				return noError;
			}
			retRef(ctx, vmOffset(rt, value));
			return noError;
		}
		index += 1;
	}

	if (!required) {
		retRef(ctx, 0);
		return noError;
	}
	return illegalArrayAccess;
}

int isDictType(symn sym) {
	if (sym == NULL || sym->name == NULL || !isTypename(sym) || castOf(sym) != CAST_val) {
		return 0;
	}
	return sym->name == type_name_map || strcmp(sym->name, type_name_map) == 0;
}

symn dictValueType(symn type) {
	if (!isDictType(type) || type->fields == NULL || type->fields->type == NULL) {
		return NULL;
	}
	// the first field is the reference to the values: `Value values[*]`
	return type->fields->type->type;
}

symn dictKeyType(symn type) {
	if (!isDictType(type)) {
		return NULL;
	}
	// the last field is the reference to the keys: `Key keys[*]`
	symn keys = type->fields;
	while (keys != NULL && keys->next != NULL) {
		keys = keys->next;
	}
	if (keys == NULL || keys->type == NULL) {
		return NULL;
	}
	return keys->type->type;
}

int isStringType(symn type) {
	if (type == NULL || !isDynamicSizeArray(type) || type->type == NULL) {
		return 0;
	}
	symn chr = type->type;
	return isTypename(chr) && castOf(chr) == CAST_i32 && chr->size == 1 && chr->name != NULL && strcmp(chr->name, type_name_chr) == 0;
}

/// Create the type of the reference to the elements: `element[*]`.
static symn newPointerArray(ccContext ctx, symn element) {
	symn array = newSymn(ctx, ATTR_stat | KIND_typ | CAST_arr);
	array->offs = vmOffset(ctx->rt, array);
	array->size = vm_ref_size;
	array->type = element;
	return array;
}

symn newDictType(ccContext ctx, symn valueType, symn keyType) {
	symn dict = newSymn(ctx, ATTR_stat | KIND_typ | CAST_val);
	symn values = newSymn(ctx, KIND_var | CAST_ptr);
	symn length = newSymn(ctx, KIND_var | refCast(ctx->type_int));
	symn keys = newSymn(ctx, KIND_var | CAST_ptr);

	// layout: {values, length, keys}, the first two members are the slice of the values
	dict->name = ccUniqueStr(ctx, type_name_map, -1, -1);
	dict->type = ctx->type_rec;
	dict->offs = vmOffset(ctx->rt, dict);
	dict->size = 3 * vm_ref_size;
	dict->fields = values;

	values->name = ccUniqueStr(ctx, tag_dict_values, -1, -1);
	values->type = newPointerArray(ctx, valueType);
	values->size = vm_ref_size;
	values->offs = 0;
	values->owner = dict;
	values->next = length;

	length->name = ccUniqueStr(ctx, "length", -1, -1);
	length->type = ctx->type_int;
	length->size = ctx->type_int->size;
	length->offs = offsetOf(vmValue, length);
	length->doc = type_doc_builtin;
	length->owner = dict;
	length->next = keys;

	keys->name = ccUniqueStr(ctx, tag_dict_keys, -1, -1);
	keys->type = newPointerArray(ctx, keyType);
	keys->size = vm_ref_size;
	keys->offs = 2 * vm_ref_size;
	keys->owner = dict;
	keys->next = NULL;
	return dict;
}

static const char *const map_lookup_str = "pointer dictLookup(pointer dict, typename type, char key[], bool required)";
static const char *const map_lookup_int = "pointer dictLookupInt(pointer dict, typename type, int64 key, bool required)";
/// Lookup the value of a dictionary by key: the keys are searched in declaration order.
static vmError dictLookup(nfcContext ctx) {
	rtContext rt = ctx->rt;
	struct nfcArgs al = rt->api.nfcArgs(ctx);
	vmOffs *dict = rt->api.nextArg(&al)->ref;
	symn type = rt->api.nextArg(&al)->ref;
	struct nfcArgArr name = {0};
	int64_t number = 0;
	int byName = ctx->proto == map_lookup_str;
	if (byName) {
		name = rt->api.nextArg(&al)->arr;
	}
	else {
		number = rt->api.nextArg(&al)->i64;
	}
	int required = rt->api.nextArg(&al)->i32 != 0;

	symn element = dictValueType(type);
	symn keyType = dictKeyType(type);
	if (dict == NULL || element == NULL || keyType == NULL) {
		return illegalState;
	}

	size_t valueSize = isFixedSizeArray(element) ? element->size : refSize(element);
	char *values = vmPointer(rt, dict[0]);
	size_t length = dict[1];
	char *keys = vmPointer(rt, dict[2]);
	if (values == NULL || keys == NULL) {
		length = 0;
	}

	if (isEnumType(keyType)) {
		// keys are stored as the values of the base type
		keyType = keyType->type;
	}
	int isUnsigned = castOf(keyType) == CAST_u32 || castOf(keyType) == CAST_u64 || castOf(keyType) == CAST_bit;
	for (size_t index = 0; index < length; index += 1) {
		int found = 0;
		if (byName) {
			// keys are slices: {reference, length}
			vmOffs *key = (vmOffs *) (keys + index * 2 * sizeof(vmOffs));
			const char *str = vmPointer(rt, key[0]);
			if (key[1] == name.length) {
				found = name.length == 0 || (str != NULL && name.ref != NULL && memcmp(str, name.ref, name.length) == 0);
			}
		}
		else {
			int64_t value = 0;
			const char *key = keys + index * keyType->size;
			switch (keyType->size) {
				default:
					return illegalState;

				case 1:
					value = isUnsigned ? (int64_t) *(uint8_t *) key : (int64_t) *(int8_t *) key;
					break;

				case 2: {
					int16_t i16;
					memcpy(&i16, key, sizeof(i16));
					value = isUnsigned ? (int64_t) (uint16_t) i16 : (int64_t) i16;
					break;
				}
				case 4: {
					int32_t i32;
					memcpy(&i32, key, sizeof(i32));
					value = isUnsigned ? (int64_t) (uint32_t) i32 : (int64_t) i32;
					break;
				}
				case 8:
					memcpy(&value, key, sizeof(value));
					break;
			}
			found = value == number;
		}
		if (found) {
			// the result is the reference of the value, to be read or written
			retRef(ctx, vmOffset(rt, values + index * valueSize));
			return noError;
		}
	}

	if (!required) {
		retRef(ctx, 0);
		return noError;
	}
	return illegalArrayAccess;
}

// int recover(variant outError, pointer args, void action(pointer args));
const char *const sys_try_exec = "int32 recover(pointer args, void action(pointer args))";
static vmError sysRecover(nfcContext ctx) {
	rtContext rt = ctx->rt;
	struct nfcArgs al = rt->api.nfcArgs(ctx);
	size_t args = argRef(ctx, rt->api.nextArg(&al)->offset);
	size_t actionOffs = argRef(ctx, rt->api.nextArg(&al)->offset);
	symn action = rt->api.lookup(rt, actionOffs, KIND_fun);

	vmError result = illegalState;
	if (action != NULL && action->offs == actionOffs) {
		#pragma pack(push, 4)
		struct { vmOffs ptr; } cbArg;
		cbArg.ptr = (vmOffs) args;
		#pragma pack(pop)
		result = rt->api.invoke(ctx, action, NULL, &cbArg, ctx->extra);
	}
	retI32(ctx, result);
	return noError;
}

/// Install the emit builtin function, and the public opcodes
static inline symn ccDefOpCode(ccContext ctx, const char *name, symn type, vmOpcode code, size_t args) {
	astn opc = newAstn(ctx, TOKEN_opc);
	if (opc == NULL) {
		return NULL;
	}

	opc->type = type;
	opc->opc.code = code;
	opc->opc.args = args;
	symn result = install(ctx, name, ATTR_stat | KIND_def, 0, type, opc);
	if (result == NULL) {
		return NULL;
	}
	result->doc = type_doc_builtin;
	return result;
}

/// Install a record type
static symn ccDefRecord(ccContext ctx, const char *name, const char *format, ccKind cast, size_t size, astn init) {
	dieif(ctx->type_rec == NULL, ERR_INTERNAL_ERROR);
	symn result = install(ctx, name, ATTR_stat | KIND_typ | cast, size, ctx->type_rec, init);
	dieif(result == NULL, ERR_INTERNAL_ERROR);
	result->doc = type_doc_builtin;
	result->fmt = format;
	return result;
}

/// Install basic types.
static void install_type(ccContext ctx, ccConfig config) {
	astn init_val = intNode(ctx, 0);

	symn type_rec = install(ctx, type_name_typ, ATTR_stat | KIND_typ | CAST_ptr, sizeof(struct symNode), NULL, NULL);
	// update required variables to be able to install other types.
	ctx->type_rec = type_rec->type = type_rec;   // TODO: !cycle: typename is instance of typename
	type_rec->doc = type_doc_builtin; // public
	type_rec->fmt = type_fmt_typename; // custom printer

	init_val->type = type_rec;	// HACK: the only type we have right now ...
	ctx->type_vid = ccDefRecord(ctx, type_name_vid, NULL, CAST_vid, 0, NULL);
	ctx->type_bol = ccDefRecord(ctx, type_name_bol, type_fmt_signed32, CAST_bit, 1, init_val);
	ctx->type_chr = ccDefRecord(ctx, type_name_chr, type_fmt_character, CAST_i32, 1, init_val);
	ctx->type_i08 = ccDefRecord(ctx, type_name_i08, type_fmt_signed32, CAST_i32, 1, init_val);
	ctx->type_i16 = ccDefRecord(ctx, type_name_i16, type_fmt_signed32, CAST_i32, 2, init_val);
	ctx->type_i32 = ccDefRecord(ctx, type_name_i32, type_fmt_signed32, CAST_i32, 4, init_val);
	ctx->type_i64 = ccDefRecord(ctx, type_name_i64, type_fmt_signed64, CAST_i64, 8, init_val);
	ctx->type_u08 = ccDefRecord(ctx, type_name_u08, type_fmt_unsigned32, CAST_u32, 1, init_val);
	ctx->type_u16 = ccDefRecord(ctx, type_name_u16, type_fmt_unsigned32, CAST_u32, 2, init_val);
	ctx->type_u32 = ccDefRecord(ctx, type_name_u32, type_fmt_unsigned32, CAST_u32, 4, init_val);
	ctx->type_u64 = ccDefRecord(ctx, type_name_u64, type_fmt_unsigned64, CAST_u64, 8, init_val);
	ctx->type_f32 = ccDefRecord(ctx, type_name_f32, type_fmt_float32, CAST_f32, 4, init_val);
	ctx->type_f64 = ccDefRecord(ctx, type_name_f64, type_fmt_float64, CAST_f64, 8, init_val);
	init_val->type = ctx->type_i64;

	if (config & install_ptr) {
		ctx->type_ptr = ccDefRecord(ctx, type_name_ptr, NULL, ATTR_opt | CAST_ptr, 1 * vm_ref_size, NULL);
	}
	if (config & install_var) {
		ctx->type_var = ccDefRecord(ctx, type_name_var, NULL, ATTR_opt | CAST_var, 2 * vm_ref_size, NULL);
	}
	if (config & install_obj) {
		ctx->type_obj = ccDefRecord(ctx, type_name_obj, NULL, CAST_obj, 1 * vm_ref_size, NULL);
	}
	ctx->type_fun = ccDefRecord(ctx, type_name_fun, NULL, CAST_ptr, 1 * vm_ref_size, NULL);

	if (vm_ref_size == 8) {
		ctx->type_int = ctx->type_i64;
	} else {
		ctx->type_int = ctx->type_i32;
	}

	if (ctx->type_ptr != NULL) {
		ctx->null_ref = install(ctx, var_name_null, ATTR_stat | ATTR_mut | ATTR_opt | KIND_def | CAST_ptr, 0, ctx->type_ptr, intNode(ctx, 0));
		ctx->null_ref->init->type = ctx->type_ptr;
		ctx->null_ref->doc = type_doc_builtin;
	}

	// cache the `length` of slices
	enter(ctx, NULL, NULL);
	ctx->length_ref = install(ctx, "length", KIND_var, ctx->type_int->size, ctx->type_int, NULL);
	leave(ctx, KIND_typ, 0, 0, NULL, NULL);
	ctx->length_ref->offs = offsetOf(vmValue, length);
	ctx->length_ref->doc = type_doc_builtin;
	ctx->length_ref->next = NULL;

	// aliases
	install(ctx, "int", ATTR_stat | KIND_def, 0, type_rec, lnkNode(ctx, ctx->type_int));

	ctx->type_str = install(ctx, type_name_str, ATTR_stat | KIND_typ | CAST_arr, vm_ref_size, ctx->type_chr, NULL);
	ctx->type_str->fmt = type_fmt_string;

	// string: slice of characters: `char[]`
	ctx->type_string = install(ctx, "string", ATTR_stat | KIND_typ | CAST_arr, 2 * vm_ref_size, ctx->type_chr, NULL);
	ctx->type_string->fields = ctx->length_ref;
	ctx->type_string->doc = type_doc_builtin;

	if (ctx->type_vid != NULL) {
		ctx->void_tag = lnkNode(ctx, ctx->type_vid);
		if (ctx->void_tag == NULL) {
			error(ctx->rt, NULL, 0, ERR_INTERNAL_ERROR);
		}
	}

	// undefined initializer: {...?}
	ctx->init_und = newAstn(ctx, STMT_beg);
	dieif(ctx->init_und == NULL, ERR_INTERNAL_ERROR);
	ctx->init_und->type = ctx->type_vid;
}

/// Install emit intrinsic.
static void install_emit(ccContext ctx, ccConfig config) {
	symn emit = install(ctx, "inline", ATTR_stat | KIND_typ | CAST_vid, 0, ctx->type_fun, NULL);
	if (emit == NULL) {
		// error already reported
		return;
	}

	emit->doc = type_doc_builtin;
	if ((config & installEopc) == installEopc && ccExtend(ctx, emit)) {
		symn type_vid = ctx->type_vid;
		symn type_bol = ctx->type_bol;

		symn type_i32 = install(ctx, "i32", ATTR_stat | KIND_typ | CAST_i32, 4, ctx->type_rec, NULL);
		symn type_i64 = install(ctx, "i64", ATTR_stat | KIND_typ | CAST_i64, 8, ctx->type_rec, NULL);
		symn type_u32 = install(ctx, "u32", ATTR_stat | KIND_typ | CAST_u32, 4, ctx->type_rec, NULL);
		symn type_u64 = install(ctx, "u64", ATTR_stat | KIND_typ | CAST_u64, 8, ctx->type_rec, NULL);
		symn type_f32 = install(ctx, "f32", ATTR_stat | KIND_typ | CAST_f32, 4, ctx->type_rec, NULL);
		symn type_f64 = install(ctx, "f64", ATTR_stat | KIND_typ | CAST_f64, 8, ctx->type_rec, NULL);
		symn type_p128 = install(ctx, "p128", ATTR_stat | KIND_typ | CAST_val, 16, ctx->type_rec, NULL);

		dieif(type_i32 == NULL, ERR_INTERNAL_ERROR);
		dieif(type_i64 == NULL, ERR_INTERNAL_ERROR);
		dieif(type_u32 == NULL, ERR_INTERNAL_ERROR);
		dieif(type_u64 == NULL, ERR_INTERNAL_ERROR);
		dieif(type_f32 == NULL, ERR_INTERNAL_ERROR);
		dieif(type_f64 == NULL, ERR_INTERNAL_ERROR);
		dieif(type_p128 == NULL, ERR_INTERNAL_ERROR);

		ccDefOpCode(ctx, "not", type_bol, opc_not, 0);
		ccDefOpCode(ctx, "ret", type_vid, opc_jmpi, 0);
		ccDefOpCode(ctx, "call", type_vid, opc_call, 0);

		ccDefOpCode(ctx, "dup1", type_i32, opc_dup1, 0);
		ccDefOpCode(ctx, "dup2", type_i64, opc_dup2, 0);
		ccDefOpCode(ctx, "dup4", type_p128, opc_dup4, 0);
		ccDefOpCode(ctx, "set1", type_vid, opc_set1, 1);
		ccDefOpCode(ctx, "set2", type_vid, opc_set2, 2);
		ccDefOpCode(ctx, "set4", type_vid, opc_set4, 4);
		ccDefOpCode(ctx, "set1_2", type_vid, opc_set1, 2);
		ccDefOpCode(ctx, "set1_3", type_vid, opc_set1, 3);
		ccDefOpCode(ctx, "set1_4", type_vid, opc_set1, 4);
		ccDefOpCode(ctx, "set1_5", type_vid, opc_set1, 5);

		// load memory indirect
		ccDefOpCode(ctx, "ldi_s8", type_i32, opc_ldis1, 0);
		ccDefOpCode(ctx, "ldi_u8", type_i32, opc_ldiu1, 0);
		ccDefOpCode(ctx, "ldi_s16", type_i32, opc_ldis2, 0);
		ccDefOpCode(ctx, "ldi_u16", type_i32, opc_ldiu2, 0);
		ccDefOpCode(ctx, "ldi32", type_i32, opc_ldi4, 0);
		ccDefOpCode(ctx, "ldi64", type_i64, opc_ldi8, 0);
		ccDefOpCode(ctx, "ldi128", type_p128, opc_ldiq, 0);

		// store memory indirect
		ccDefOpCode(ctx, "sti8", type_vid, opc_sti1, 0);
		ccDefOpCode(ctx, "sti16", type_vid, opc_sti2, 0);
		ccDefOpCode(ctx, "sti32", type_vid, opc_sti4, 0);
		ccDefOpCode(ctx, "sti64", type_vid, opc_sti8, 0);
		ccDefOpCode(ctx, "sti128", type_vid, opc_stiq, 0);

		if (ccExtend(ctx, type_u32) != NULL) {
			type_u32->doc = type_doc_builtin;
			ccDefOpCode(ctx, "cmt", type_u32, u32_cmt, 0);
			ccDefOpCode(ctx, "and", type_u32, u32_and, 0);
			ccDefOpCode(ctx, "xor", type_u32, u32_xor, 0);
			ccDefOpCode(ctx, "or", type_u32, u32_ior, 0);
			ccDefOpCode(ctx, "mul", type_u32, u32_mul, 0);
			ccDefOpCode(ctx, "div", type_u32, u32_div, 0);
			ccDefOpCode(ctx, "rem", type_u32, u32_rem, 0);

			ccDefOpCode(ctx, "clt", type_bol, u32_clt, 0);
			ccDefOpCode(ctx, "cgt", type_bol, u32_cgt, 0);

			ccDefOpCode(ctx, "shl", type_u32, u32_shl, 0);
			ccDefOpCode(ctx, "shr", type_u32, u32_shr, 0);
			ccDefOpCode(ctx, "sar", type_u32, u32_sar, 0);

			ccDefOpCode(ctx, "i64", type_i64, u32_i64, 0);
			ccDefOpCode(ctx, "swap", type_u32, p4x_swz, 1 | 0 << 2 | 2 << 4 | 3 << 6); // todo: requires 4 elements on stack
			ccEnd(ctx, type_u32);
		}

		if (ccExtend(ctx, type_u64) != NULL) {
			type_u64->doc = type_doc_builtin;
			ccDefOpCode(ctx, "cmt", type_u64, u64_cmt, 0);
			ccDefOpCode(ctx, "and", type_u64, u64_and, 0);
			ccDefOpCode(ctx, "xor", type_u64, u64_xor, 0);
			ccDefOpCode(ctx, "or", type_u64, u64_ior, 0);
			ccDefOpCode(ctx, "mul", type_u64, u64_mul, 0);
			ccDefOpCode(ctx, "div", type_u64, u64_div, 0);
			ccDefOpCode(ctx, "rem", type_u64, u64_rem, 0);

			ccDefOpCode(ctx, "clt", type_bol, u64_clt, 0);
			ccDefOpCode(ctx, "cgt", type_bol, u64_cgt, 0);

			ccDefOpCode(ctx, "shl", type_u64, u64_shl, 0);
			ccDefOpCode(ctx, "shr", type_u64, u64_shr, 0);
			ccDefOpCode(ctx, "sar", type_u64, u64_sar, 0);

			ccDefOpCode(ctx, "i32", type_i32, i64_i32, 0); // keep low part, not sign related
			ccDefOpCode(ctx, "u32", type_u32, i64_i32, 0); // keep low part, not sign related
			ccDefOpCode(ctx, "swap", type_u64, p4x_swz, 2 | 3 << 2 | 0 << 4 | 1 << 6);
			ccEnd(ctx, type_u64);
		}

		if (ccExtend(ctx, type_i32) != NULL) {
			type_i32->doc = type_doc_builtin;
			ccDefOpCode(ctx, "neg", type_i32, i32_neg, 0);
			ccDefOpCode(ctx, "add", type_i32, i32_add, 0);
			ccDefOpCode(ctx, "sub", type_i32, i32_sub, 0);
			ccDefOpCode(ctx, "mul", type_i32, i32_mul, 0);
			ccDefOpCode(ctx, "div", type_i32, i32_div, 0);
			ccDefOpCode(ctx, "rem", type_i32, i32_rem, 0);

			ccDefOpCode(ctx, "ceq", type_bol, i32_ceq, 0);
			ccDefOpCode(ctx, "clt", type_bol, i32_clt, 0);
			ccDefOpCode(ctx, "cgt", type_bol, i32_cgt, 0);

			ccDefOpCode(ctx, "bool", type_i32, i32_bol, 0);
			ccDefOpCode(ctx, "i64", type_i64, i32_i64, 0);
			ccDefOpCode(ctx, "f32", type_f32, i32_f32, 0);
			ccDefOpCode(ctx, "f64", type_f64, i32_f64, 0);
			ccEnd(ctx, type_i32);
		}

		if (ccExtend(ctx, type_i64) != NULL) {
			type_i64->doc = type_doc_builtin;
			ccDefOpCode(ctx, "neg", type_i64, i64_neg, 0);
			ccDefOpCode(ctx, "add", type_i64, i64_add, 0);
			ccDefOpCode(ctx, "sub", type_i64, i64_sub, 0);
			ccDefOpCode(ctx, "mul", type_i64, i64_mul, 0);
			ccDefOpCode(ctx, "div", type_i64, i64_div, 0);
			ccDefOpCode(ctx, "rem", type_i64, i64_rem, 0);

			ccDefOpCode(ctx, "ceq", type_bol, i64_ceq, 0);
			ccDefOpCode(ctx, "clt", type_bol, i64_clt, 0);
			ccDefOpCode(ctx, "cgt", type_bol, i64_cgt, 0);

			ccDefOpCode(ctx, "i32", type_i32, i64_i32, 0);
			ccDefOpCode(ctx, "bool", type_i64, i64_bol, 0);
			ccDefOpCode(ctx, "f32", type_f32, i64_f32, 0);
			ccDefOpCode(ctx, "f64", type_f64, i64_f64, 0);
			ccDefOpCode(ctx, "u32", type_vid, i64_i32, 0); // keep low part, not sign related
			ccEnd(ctx, type_i64);
		}

		if (ccExtend(ctx, type_f32) != NULL) {
			type_f32->doc = type_doc_builtin;
			ccDefOpCode(ctx, "neg", type_f32, f32_neg, 0);
			ccDefOpCode(ctx, "add", type_f32, f32_add, 0);
			ccDefOpCode(ctx, "sub", type_f32, f32_sub, 0);
			ccDefOpCode(ctx, "mul", type_f32, f32_mul, 0);
			ccDefOpCode(ctx, "div", type_f32, f32_div, 0);
			ccDefOpCode(ctx, "rem", type_f32, f32_rem, 0);

			ccDefOpCode(ctx, "ceq", type_bol, f32_ceq, 0);
			ccDefOpCode(ctx, "clt", type_bol, f32_clt, 0);
			ccDefOpCode(ctx, "cgt", type_bol, f32_cgt, 0);

			ccDefOpCode(ctx, "i32", type_i32, f32_i32, 0);
			ccDefOpCode(ctx, "i64", type_i64, f32_i64, 0);
			ccDefOpCode(ctx, "bool", type_bol, f32_bol, 0);
			ccDefOpCode(ctx, "f64", type_f64, f32_f64, 0);
			ccEnd(ctx, type_f32);
		}

		if (ccExtend(ctx, type_f64) != NULL) {
			type_f64->doc = type_doc_builtin;
			ccDefOpCode(ctx, "neg", type_f64, f64_neg, 0);
			ccDefOpCode(ctx, "add", type_f64, f64_add, 0);
			ccDefOpCode(ctx, "sub", type_f64, f64_sub, 0);
			ccDefOpCode(ctx, "mul", type_f64, f64_mul, 0);
			ccDefOpCode(ctx, "div", type_f64, f64_div, 0);
			ccDefOpCode(ctx, "rem", type_f64, f64_rem, 0);

			ccDefOpCode(ctx, "ceq", type_bol, f64_ceq, 0);
			ccDefOpCode(ctx, "clt", type_bol, f64_clt, 0);
			ccDefOpCode(ctx, "cgt", type_bol, f64_cgt, 0);

			ccDefOpCode(ctx, "i32", type_i32, f64_i32, 0);
			ccDefOpCode(ctx, "i64", type_i64, f64_i64, 0);
			ccDefOpCode(ctx, "f32", type_bol, f64_f32, 0);
			ccDefOpCode(ctx, "bool", type_f64, f64_bol, 0);
			ccEnd(ctx, type_f64);
		}

		if (ccExtend(ctx, type_p128) != NULL) {
			type_p128->doc = type_doc_builtin;
			ccDefOpCode(ctx, "neg4f", type_p128, v4f_neg, 0);
			ccDefOpCode(ctx, "add4f", type_p128, v4f_add, 0);
			ccDefOpCode(ctx, "sub4f", type_p128, v4f_sub, 0);
			ccDefOpCode(ctx, "mul4f", type_p128, v4f_mul, 0);
			ccDefOpCode(ctx, "div4f", type_p128, v4f_div, 0);

			ccDefOpCode(ctx, "min4f", type_p128, v4f_min, 0);
			ccDefOpCode(ctx, "max4f", type_p128, v4f_max, 0);

			ccDefOpCode(ctx, "neg2d", type_p128, v2d_neg, 0);
			ccDefOpCode(ctx, "add2d", type_p128, v2d_add, 0);
			ccDefOpCode(ctx, "sub2d", type_p128, v2d_sub, 0);
			ccDefOpCode(ctx, "mul2d", type_p128, v2d_mul, 0);
			ccDefOpCode(ctx, "div2d", type_p128, v2d_div, 0);

			ccDefOpCode(ctx, "min2d", type_p128, v2d_min, 0);
			ccDefOpCode(ctx, "max2d", type_p128, v2d_max, 0);

			ccDefOpCode(ctx, "ceq", type_bol, v4f_ceq, 0);
			ccDefOpCode(ctx, "dp3", type_f32, v4f_dp3, 0);
			ccDefOpCode(ctx, "dp4", type_f32, v4f_dp4, 0);
			ccDefOpCode(ctx, "dph", type_f32, v4f_dph, 0);

			if ((config & installEswz) == installEswz) {
				rtContext rt = ctx->rt;
				for (size_t i = 0; i < 256; i += 1) {
					if (rt->_end - rt->_beg < 5) {
						fatal(ERR_MEMORY_OVERRUN);
						return;
					}
					rt->_beg[0] = (unsigned char) "xyzw"[(i >> 0) & 3];
					rt->_beg[1] = (unsigned char) "xyzw"[(i >> 2) & 3];
					rt->_beg[2] = (unsigned char) "xyzw"[(i >> 4) & 3];
					rt->_beg[3] = (unsigned char) "xyzw"[(i >> 6) & 3];
					rt->_beg[4] = 0;
					const char *name = ccUniqueStr(ctx, (char *) rt->_beg, -1, -1);
					ccDefOpCode(ctx, name, type_p128, p4x_swz, i);
				}
			}
			ccEnd(ctx, type_p128);
		}

		symn opc;
		if ((opc = ccBegin(ctx, "cvt")) != NULL) {
			// todo: remove unsafe duplicates
			ccDefOpCode(ctx, "f32_u32", type_vid, f32_i32, 0);
			ccDefOpCode(ctx, "f32_u64", type_vid, f32_i64, 0);
			ccDefOpCode(ctx, "f64_u32", type_vid, f64_i32, 0);
			ccDefOpCode(ctx, "f64_u64", type_vid, f64_i64, 0);
			ccDefOpCode(ctx, "u32_f32", type_vid, i32_f32, 0);
			ccDefOpCode(ctx, "u32_f64", type_vid, i32_f64, 0);
			ccDefOpCode(ctx, "u64_f32", type_vid, i64_f32, 0);
			ccDefOpCode(ctx, "u64_f64", type_vid, i64_f64, 0);
			ccEnd(ctx, opc);
		}
		ccEnd(ctx, emit);
		ctx->emit_opc = emit;
	}
}

/**
 * Install base functions.
 *
 * @param ctx Compiler context.
 * @param config What to install.
 * @param onHalt the function to be invoked when execution stops.
 * @returns 0 on success
 */
static int install_base(ccContext ctx, ccConfig config, vmError onHalt(nfcContext)) {
	//! halt must be the first native call.
	int error = !ccAddCall(ctx, onHalt, "void halt()");

	// recover
	if (!error && ctx->type_ptr != NULL) {
		ctx->libc_try = ccAddCall(ctx, sysRecover, sys_try_exec);
		if (ctx->libc_try == NULL) {
			error = 2;
		}
		if (!error && ccExtend(ctx, ctx->libc_try)) {
			ctx->libc_try->doc = "Execute an action, recovering the execution if it fails.";
			// error codes returned
			error = error || !ccDefInt(ctx, "noError", noError);
			error = error || !ccDefInt(ctx, "illegalState", illegalState);
			error = error || !ccDefInt(ctx, "stackOverflow", stackOverflow);
			error = error || !ccDefInt(ctx, "divisionByZero", divisionByZero);
			error = error || !ccDefInt(ctx, "illegalInstruction", illegalInstruction);
			error = error || !ccDefInt(ctx, "illegalMemoryAccess", illegalMemoryAccess);
			error = error || !ccDefInt(ctx, "illegalArrayAccess", illegalArrayAccess);
			error = error || !ccDefInt(ctx, "nativeCallError", nativeCallError);
			ccEnd(ctx, ctx->libc_try);
		}
	}
	// raise(fatal, error, warn, info, debug, trace)
	if (ctx->type_var != NULL) {
		ctx->libc_dbg = ccAddCall(ctx, sysRaise, sys_raise);
		if (ctx->libc_dbg == NULL) {
			error = 2;
		}
		if (!error && ccExtend(ctx, ctx->libc_dbg)) {
			ctx->libc_dbg->doc = "Report messages or raise errors.";
			error = error || !ccDefInt(ctx, "abort", raiseFatal);
			error = error || !ccDefInt(ctx, "error", raiseError);
			error = error || !ccDefInt(ctx, "print", raisePrint);
			error = error || !ccDefInt(ctx, "warn", raiseWarn);
			error = error || !ccDefInt(ctx, "info", raiseInfo);
			error = error || !ccDefInt(ctx, "debug", raiseDebug);
			error = error || !ccDefInt(ctx, "verbose", raiseVerbose);
			// trace levels
			error = error || !ccDefInt(ctx, "noTrace", 0);
			error = error || !ccDefInt(ctx, "defTrace", 128);
			ccEnd(ctx, ctx->libc_dbg);
		}
	}

	// lookup the value of an enumeration by name: `Enum[name]`
	if (ctx->type_rec != NULL && ctx->type_str != NULL) {
		ctx->libc_enm = ccAddCall(ctx, enumLookup, enm_lookup);
		if (ctx->libc_enm == NULL) {
			error = 2;
		}
		else {
			// hidden from user code, used only by the compiler
			ctx->libc_enm->name = ccUniqueStr(ctx, ".enumLookup", -1, -1);
		}

		// lookup the value of a dictionary by key: `dictionary[key]`
		ctx->libc_map = ccAddCall(ctx, dictLookup, map_lookup_str);
		ctx->libc_map_int = ccAddCall(ctx, dictLookup, map_lookup_int);
		if (ctx->libc_map == NULL || ctx->libc_map_int == NULL) {
			error = 2;
		}
		else {
			// hidden from user code, used only by the compiler
			ctx->libc_map->name = ccUniqueStr(ctx, tag_dict_lookup, -1, -1);
			ctx->libc_map_int->name = ccUniqueStr(ctx, tag_dict_lookup_int, -1, -1);
		}
	}

	// 4 reflection
	if (ctx->type_rec != NULL && ctx->type_var != NULL) {
		enter(ctx, NULL, ctx->type_var);

		if ((config & installLibs) != 0) {
			error = error || !(ctx->libc_var_as = ccAddCall(ctx, variantHelpers, variant_as));
			error = error || !(ctx->libc_var_as_opt = ccAddCall(ctx, variantHelpers, variant_as_opt));
			error = error || !ccAddCall(ctx, variantHelpers, variant_get_type);
			error = error || !ccAddCall(ctx, variantHelpers, variant_get_data);
		}

		dieif(ctx->type_var->fields != NULL, ERR_INTERNAL_ERROR);
		ctx->type_var->fields = leave(ctx, KIND_def, 0, 0, NULL, ctx->type_var->fields);


		enter(ctx, NULL, ctx->type_rec);

		if ((config & installLibs) != 0) {
			symn field;
			if ((field = install(ctx, "size", KIND_var, vm_stk_align, ctx->type_int, NULL))) {
				field->offs = offsetOf(struct symNode, size);
				field->doc = type_doc_builtin;
			} else {
				error = 1;
			}
			if ((field = install(ctx, "offset", KIND_var, vm_stk_align, ctx->type_int, NULL))) {
				field->offs = offsetOf(struct symNode, offs);
				field->doc = type_doc_builtin;
				field->fmt = "@%06x";
			} else {
				error = 1;
			}

			error = error || !ccAddCall(ctx, typenameReflect, type_get_base);
			error = error || !(field = ccAddCall(ctx, typenameReflect, type_get_file));
			if (field != NULL && field->params != NULL) {
				// hack: change return type from pointer to string
				field->params->type = ctx->type_str;
			}
			error = error || !ccAddCall(ctx, typenameReflect, type_get_line);
			error = error || !(field = ccAddCall(ctx, typenameReflect, type_get_name));
			if (field != NULL && field->params != NULL) {
				// hack: change return type from pointer to string
				field->params->type = ctx->type_str;
			}
			error = error || !ccAddCall(ctx, typenameReflect, type_ref_size);
			error = error || !ccAddCall(ctx, typenameReflect, type_get_field);
			error = error || !ccAddCall(ctx, typenameReflect, type_get_fields);
			error = error || !ccAddCall(ctx, typenameReflect, type_get_lookup);
			error = error || !ccAddCall(ctx, typenameReflect, type_get_is_ind);
			error = error || !ccAddCall(ctx, typenameReflect, type_get_is_opt);
			error = error || !ccAddCall(ctx, typenameReflect, type_get_is_mut);
			error = error || !ccAddCall(ctx, typenameReflect, type_get_next);
			if ((field = ccAddCall(ctx, typenameReflect, type_can_assign)) != NULL && ccExtend(ctx, field)) {
				// flags of the check: `typename.canAssign(type, value, typename.canAssign.strict)`
				error = error || !ccDefInt(ctx, "strict", CAST_ptr);
				error = error || !ccDefInt(ctx, "mutable", ATTR_mut);
				error = error || !ccDefInt(ctx, "optional", ATTR_opt);
				ccEnd(ctx, field);
			} else {
				error = 1;
			}

			/* TODO: more 4 reflection
			error = error || !ccAddCall(rt, typenameReflect, "variant lookup(variant &obj, int options, string name, variant args...)");
			error = error || !ccAddCall(rt, typenameReflect, "variant invoke(variant &obj, int options, string name, variant args...)");
			// setValue and getValue can be done with lookup and invoke
			error = error || !ccAddCall(rt, typenameReflect, "variant setValue(typename field, variant value)");
			error = error || !ccAddCall(rt, typenameReflect, "variant getValue(typename field)");

			error = error || !ccAddCall(rt, typenameReflect, "bool instanceOf(typename type, variant obj)");
			//~ */
		}

		dieif(ctx->type_rec->fields != NULL, ERR_INTERNAL_ERROR);
		ctx->type_rec->fields = leave(ctx, KIND_def, 0, 0, NULL, ctx->type_rec->fields);
	}

	if (ctx->type_obj != NULL && ctx->type_rec != NULL) {
		enter(ctx, NULL, ctx->type_obj);

		symn field;
		if ((field = install(ctx, tag_name_type, KIND_var | CAST_ptr, vm_ref_size, ctx->type_rec, NULL))) {
			field->offs = 0;
		} else {
			error = 1;
		}

		if ((config & installLibs) != 0) {
			error = error || !(ctx->libc_new = ccAddCall(ctx, objectHelpers, object_create));
			error = error || !(ctx->libc_ini = ccAddCall(ctx, objectHelpers, object_init));
			error = error || !ccAddCall(ctx, objectHelpers, object_destroy);
			error = error || !(ctx->libc_obj_as = ccAddCall(ctx, objectHelpers, object_cast));
			error = error || !(ctx->libc_obj_as_opt = ccAddCall(ctx, objectHelpers, object_cast_opt));
			error = error || !ccAddCall(ctx, objectHelpers, object_type);
		}

		dieif(ctx->type_obj->fields != NULL, ERR_INTERNAL_ERROR);
		ctx->type_obj->fields = leave(ctx, KIND_def, 0, 0, NULL, ctx->type_obj->fields);
	}

	return error;
}

ccContext ccInit(rtContext ctx, ccConfig config, vmError onHalt(nfcContext)) {
	dieif(ctx->cc != NULL, ERR_INTERNAL_ERROR);
	dieif(ctx->_beg != ctx->_mem + 1, ERR_INTERNAL_ERROR);
	dieif(ctx->_end != ctx->_mem + ctx->_size, ERR_INTERNAL_ERROR);

	ctx->_end -= sizeof(struct ccContextRec);
	if (ctx->_end < ctx->_beg) {
		fatal(ERR_MEMORY_OVERRUN);
		return NULL;
	}

	ccContext cc = (ccContext) ctx->_end;
	memset(cc, 0, sizeof(struct ccContextRec));
	initBuff(&cc->jumps, 1, sizeof(struct jumpToFix));

	cc->rt = ctx;
	ctx->cc = cc;

	cc->unit = cmplUnit;
	cc->genDocumentation = 0;
	cc->genStaticGlobals = 1;
	cc->errPrivateAccess = 1;
	cc->errUninitialized = 1;
	cc->errOptionalAssign = 1;

	install_type(cc, config);
	install_emit(cc, config);
	install_base(cc, config, onHalt);

	cc->root = newAstn(cc, STMT_beg);
	cc->root->type = cc->type_vid;

	return cc;
}

//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ Todo

symn rtLookup(rtContext ctx, size_t offset, ccKind filter) {
	dieif(offset > ctx->_size, ERR_INVALID_OFFSET, offset);
	if (offset >= ctx->vm.px + px_size) {
		// local variable on stack ?
		return NULL;
	}

	symn sym = ctx->main;
	if (offset >= sym->offs && offset < sym->offs + sym->size) {
		// is the main function ?
		return sym;
	}

	ccKind filterStat = filter & ATTR_stat;
	ccKind filterKind = filter & MASK_kind;
	ccKind filterCast = filter & MASK_cast;
	for (sym = sym->fields; sym; sym = sym->global) {
		if (filterStat && (sym->kind & ATTR_stat) != filterStat) {
			continue;
		}
		ccKind symKind = sym->kind & MASK_kind;
		if (filterKind && symKind != filterKind) {
			continue;
		}
		if (filterCast && (sym->kind & MASK_cast) != filterCast) {
			continue;
		}
		if (offset == sym->offs) {
			return sym;
		}
		if (symKind == KIND_def) {
			// skip inline symbols
			continue;
		}

		size_t size;
		if (symKind == KIND_typ) {
			// size of a type is typename->size
			size = sym->type->size;
		} else {
			size = refSize(sym);
		}
		if (offset > sym->offs && offset < sym->offs + size) {
			return sym;
		}
	}
	return NULL;
}
