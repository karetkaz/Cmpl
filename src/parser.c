/**
 * convert token stream to an abstract syntax tree.
 */
#include <limits.h>
#include "tree.h"
#include "type.h"
#include "lexer.h"
#include "printer.h"
#include "compiler.h"
#include "util.h"
#include "code.h"

static const char *unknown_tag = "<?>";

//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ Utils
static inline int isMember(symn sym) {
	if (sym->owner == NULL) {
		// global variable
		return 0;
	}
	return isTypename(sym->owner);
}
static inline void addHead(astn list, astn node) {
	dieif(list == NULL, ERR_INTERNAL_ERROR);
	dieif(list->kind != STMT_beg, ERR_INTERNAL_ERROR);

	node->next = list->lst.head;
	list->lst.head = node;
	if (list->lst.tail == NULL) {
		list->lst.tail = node;
	}
}
static inline void addTail(astn list, astn node) {
	dieif(list == NULL, ERR_INTERNAL_ERROR);
	dieif(list->kind != STMT_beg, ERR_INTERNAL_ERROR);

	if (list->lst.tail != NULL) {
		list->lst.tail->next = node;
	}
	else {
		list->lst.head = node;
	}
	list->lst.tail = node;
}
/// Add length property to arrays.
static inline void addLength(ccContext ctx, symn sym, astn init) {
	dieif(sym->fields != NULL, ERR_INTERNAL_ERROR);

	if (init == NULL) {
		// add dynamic length field to slices
		sym->fields = ctx->length_ref;
		return;
	}

	// add static length to array
	enter(ctx, NULL, NULL);
	ccKind kind = ATTR_stat | KIND_def | refCast(ctx->type_int);
	symn length = install(ctx, "length", kind, ctx->type_int->size, ctx->type_int, init);
	if (length != NULL) {
		length->doc = type_doc_builtin;
	}
	sym->fields = leave(ctx, KIND_def, 0, 0, NULL, NULL);
}

static inline int pushBackTypeExpr(ccContext ctx, astn ast) {
	if (!isTypeExpr(ast)) {
		return 0;
	}
	if (ast->kind == OPER_dot) {
		// todo: recycle the tree `Type1.Type2...`
		backToken(ctx, lnkNode(ctx, linkOf(ast, 0)));
	} else {
		backToken(ctx, ast);
	}
	return 1;
}

static inline symn tagType(ccContext ctx, astn tag) {
	symn tagType = ctx->symbolStack[tag->id.hash % lengthOf(ctx->symbolStack)];
	tagType = lookup(ctx, tagType, tag, NULL, 0, 0);
	if (tagType != NULL && isTypename(tagType)) {
		return tagType;
	}
	return NULL;
}

static inline const char * docText(astn ast) {
	dieif(ast != NULL && !(ast->kind == TOKEN_doc || ast->kind == TOKEN_var), ERR_INTERNAL_ERROR": %+t", ast);
	return ast == NULL ? NULL : ast->id.name;
}

astn tagNode(ccContext ctx, const char *name) {
	if (ctx == NULL || name == NULL) {
		return NULL;
	}
	astn ast = newAstn(ctx, TOKEN_var);
	if (ast == NULL) {
		return NULL;
	}
	size_t len = strlen(name);
	ast->file = ctx->file;
	ast->line = ctx->line;
	ast->type = NULL;
	ast->id.link = NULL;
	ast->id.hash = rehash(name, len);
	ast->id.name = ccUniqueStr(ctx, name, len, ast->id.hash);
	return ast;
}

/**
 * Inline the content of a file relative to the path of the file that inlines it.
 * @param ctx Compiler context.
 * @param tag The ast node containing which file to inline.
 */
static int ccInline(ccContext ctx, astn tag) {
	if (tag->type != ctx->type_str) {
		return 0;
	}
	if (*tag->id.name == '*') {
		// `inline "*directive";` is a documentation placeholder, nothing to inline
		return 0;
	}

	char buff[PATH_MAX] = {0};
	if (strncmp(tag->id.name, "./", 2) == 0 || strncmp(tag->id.name, "../", 3) == 0) {
		// relative path, use the current folder as search folder
		if (absolutePath(tag->file, buff, sizeof(buff)) == NULL) {
			fatal(ERR_INTERNAL_ERROR);
		}
		// replace the file name
		char *path = strrchr(buff, '/');
		if (path == NULL) {
			// TODO: replace '\' with '/' on windows before this
			path = strrchr(buff, '\\');
		}
		if (path != NULL) {
			*(path += 1) = 0;
		}
	}
	else if (strncmp(tag->id.name, "/", 1) != 0) {
		// not absolute path, use the $CMPL_HOME folder as search folder
		if (absolutePath(ctx->home, buff, sizeof(buff)) == NULL) {
			return -1;
		}

		size_t len = strlen(buff) - 1;
		if (buff[len] != '/') {
			strncat(buff, "/", sizeof(buff) - len);
		}
	}

	// convert windows path names to linux path names
	for (char *ptr = buff; *ptr; ++ptr) {
		if (*ptr == '\\') {
			*ptr = '/';
		}
	}

	strncat(buff, tag->id.name, sizeof(buff) - strlen(buff) - 1);
	if (absolutePath(buff, buff, sizeof(buff)) == NULL) {
		return -1;
	}
	char *path = relativeToCWD(buff);
	printLog(ctx->rt, raiseDebug, tag->file, tag->line, WARN_INLINE_FILE, path);
	return ccParse(ctx, path, 1, NULL);
}

/**
 * Install a new symbol: alias, type, variable or function.
 *
 * @param kind Kind of symbol: (KIND_def, KIND_typ, KIND_fun, KIND_var)
 * @param tag Parsed tree node representing the symbol.
 * @param type Type of symbol.
 * @return The symbol.
 */
static symn declare(ccContext ctx, ccKind kind, astn tag, symn type, symn params, const char *doc) {
	if (tag == NULL || tag->kind != TOKEN_var) {
		fatal(ERR_INTERNAL_ERROR": identifier expected, not: %t", tag);
		return NULL;
	}

	size_t size = type->size;
	switch (kind & MASK_kind) {
		default: break;
		case KIND_def:
		case KIND_typ:
		case KIND_fun:
			// declaring a new type or alias, start with size 0
			// struct Complex { ... }
			size = 0;
			break;

		case KIND_var:
			switch (kind & MASK_cast) {
				default: break;
				case CAST_ptr:
				case CAST_obj:
					size = vm_ref_size;
			}
			break;
	}
	symn def = install(ctx, tag->id.name, kind, size, type, NULL);

	if (def == NULL) {
		return NULL;
	}

	tag->id.link = def;
	tag->type = type;

	def->unit = ctx->unit;
	def->file = tag->file;
	def->line = tag->line;
	def->params = params;
	def->use = tag;
	def->tag = tag;
	def->doc = doc;

	addUsage(def, tag);

	for (symn ptr = def->next; ptr; ptr = ptr->next) {
		if (ptr->name == NULL) {
			continue;
		}

		// generated variable
		if (ptr->name[0] == '.') {
			continue;
		}

		if (def->tag == ptr->tag && def->params == ptr->params) {
			// same definition, static virtual method
			continue;
		}

		if (strcmp(def->name, ptr->name) != 0) {
			continue;
		}

		if ((params == NULL || ptr->params == NULL) && params != ptr->params) {
			// allow function and variable name to be the same
			continue;
		}

		if (params != NULL && ptr->params != NULL && !canAssign(ctx, ptr, tag, 0)) {
			// allow function overriding
			continue;
		}

		// test if override is possible
		if (ptr->owner != NULL && def->owner != NULL && isObjectType(def->owner)) {
			if (isFunction(def) && !isStatic(def) && !isStatic(ptr) && isVariable(ptr) && isInvokable(ptr)) {
				debug(ctx->rt, def->file, def->line, WARN_FUNCTION_OVERRIDE, ptr);
				if (doc == NULL && ptr->doc != NULL) {
					def->doc = ptr->doc;
				}
				def->override = ptr;
				break;
			}
		}

		if (kind == (ATTR_stat | KIND_typ | CAST_vid)) {
			debug(ctx->rt, def->file, def->line, WARN_EXTENDING_NAMESPACE, ptr);
			def->fields = ptr->fields;
			break;
		}

		// test if overwrite is possible (forward function implementation)
		if (ptr->init == NULL && ptr->owner == def->owner && def->nest == ptr->nest) {
			if (isFunction(def) && isVariable(ptr) && isInvokable(ptr)) {
				debug(ctx->rt, def->file, def->line, WARN_FUNCTION_OVERWRITE, ptr);
				ptr->init = lnkNode(ctx, def);
				break;
			}
		}

		if (ptr->owner == def->owner && ptr->nest >= def->nest && strcmp(def->name, unknown_tag) != 0) {
			error(ctx->rt, def->file, def->line, ERR_DECLARATION_REDEFINED, def);
			if (ptr->file && ptr->line) {
				error(ctx->rt, ptr->file, ptr->line, INFO_PREVIOUS_DEFINITION, ptr);
			}
		} else {
			debug(ctx->rt, def->file, def->line, WARN_DECLARATION_REDEFINED, def);
			if (ptr->file && ptr->line) {
				debug(ctx->rt, ptr->file, ptr->line, INFO_PREVIOUS_DEFINITION, ptr);
			}
		}
	}

	// if the tag is a typename it should return an instance of this type
	if (params != NULL) {
		symn tagTyp = tagType(ctx, tag);
		if (tagTyp != NULL && params->type != tagTyp) {
			error(ctx->rt, tag->file, tag->line, WARN_FUNCTION_TYPENAME, tag, params->type);
		}
	}

	return def;
}

const char *const doc_tag_inline = ".doc-inline";
const char *const doc_tag_statement = ".doc-statement";

/**
 * Preserve a doc-comment that has no declaration to attach to (a heading
 * stacked before another heading, or a doc-comment sitting in front of an
 * `inline` statement or an ordinary, non-declaring statement) as a synthetic,
 * void-typed placeholder symbol, mirroring the existing `.result` convention
 * (a plain KIND_var installed under a fixed, dot-prefixed name). Only does
 * anything when the compiler was asked to retain documentation; otherwise
 * this is a no-op and the caller is expected to keep warning as it does today.
 *
 * @param ctx Compiler context.
 * @param doc Documentation node; nothing happens if NULL, unless `init` is a documentation placeholder.
 * @param init the file to be included.
 * @param name One of doc_tag_inline/doc_tag_statement.
 * @return The placeholder's tag node, or NULL if nothing was declared.
 */
static astn declareDocSymbol(ccContext ctx, astn doc, astn init, const char *name) {
	if (!ctx->genDocumentation) {
		return NULL;
	}
	// documentation placeholders (`inline "*directive";`) are preserved even without a doc comment
	int placeholder = init != NULL && init->type == ctx->type_str && *init->id.name == '*';
	if (doc == NULL && !placeholder) {
		return NULL;
	}

	dieif(doc != NULL && doc->kind != TOKEN_doc, ERR_INTERNAL_ERROR);
	astn tag = tagNode(ctx, name);
	tag->file = doc != NULL ? doc->file : init->file;
	tag->line = doc != NULL ? doc->line : init->line;

	symn def = declare(ctx, KIND_def, tag, ctx->type_vid, NULL, doc != NULL ? doc->id.name : "");
	if (def == NULL) {
		return NULL;
	}

	def->init = init;
	return tag;
}

/// expand compound assignment expressions like `a += 1` into `a = a + 1`
static astn expandAssignment(ccContext ctx, astn root) {
	astn tmp = NULL;
	switch (root->kind) {
		default:
			break;

		case ASGN_add:
			tmp = newAstn(ctx, OPER_add);
			break;

		case ASGN_sub:
			tmp = newAstn(ctx, OPER_sub);
			break;

		case ASGN_mul:
			tmp = newAstn(ctx, OPER_mul);
			break;

		case ASGN_div:
			tmp = newAstn(ctx, OPER_div);
			break;

		case ASGN_mod:
			tmp = newAstn(ctx, OPER_mod);
			break;

		case ASGN_shl:
			tmp = newAstn(ctx, OPER_shl);
			break;

		case ASGN_shr:
			tmp = newAstn(ctx, OPER_shr);
			break;

		case ASGN_and:
			tmp = newAstn(ctx, OPER_and);
			break;

		case ASGN_ior:
			tmp = newAstn(ctx, OPER_ior);
			break;

		case ASGN_xor:
			tmp = newAstn(ctx, OPER_xor);
			break;
	}
	if (tmp != NULL) {
		// convert `a += 1` into `a = a + 1`
		tmp->op.rhso = root->op.rhso;
		tmp->op.lhso = root->op.lhso;
		tmp->file = root->file;
		tmp->line = root->line;
		root->kind = ASGN_set;
		root->op.rhso = tmp;
	}
	return root;
}

/// expand expression or declaration to statement
static astn expand2Statement(ccContext ctx, astn node, int block) {
	astn result = newAstn(ctx, block ? STMT_beg : STMT_end);
	if (result != NULL) {
		result->type = ctx->type_vid;
		result->file = node->file;
		result->line = node->line;
		result->stmt.stmt = node;
	}
	return result;
}

static astn expandInitializer(ccContext ctx, symn variable, astn initializer);

/** Check if a type can be initialized with `{}` (recursive rule):
 * every non-static field has a default initializer,
 * or its type is itself default-initializable.
 */
static int isDefaultInitializable(ccContext ctx, symn type) {
	if (type->init != NULL) {
		return 1;
	}
	switch (castOf(type)) {
		default:
			return 0;

		case CAST_bit:
		case CAST_i32:
		case CAST_u32:
		case CAST_i64:
		case CAST_u64:
		case CAST_f32:
		case CAST_f64:
			// primitives default to zero
			return 1;

		case CAST_val:
			break;
	}
	if (isArrayType(type)) {
		// todo: array elements with default initializers
		return 0;
	}
	for (symn field = type->fields; field != NULL; field = field->next) {
		if (isStatic(field)) {
			continue;
		}
		if (field->name != NULL && *field->name == '.') {
			continue;
		}
		if (field->init != NULL) {
			continue;
		}
		if (!isDefaultInitializable(ctx, field->type)) {
			return 0;
		}
	}
	return 1;
}

/// Check if the variable is, or is part of the static table with the values of an enumeration.
static int isEnumTableAst(astn variable) {
	while (variable != NULL && (variable->kind == OPER_idx || variable->kind == OPER_dot)) {
		variable = variable->op.lhso;
	}
	return variable != NULL && variable->kind == TOKEN_var && isEnumTable(variable->id.link);
}

static astn expandInitializerObj(ccContext ctx, astn variable, astn initializer, astn list);

/// Check if the type can be used as the type of the keys of a dictionary: string, integers and enumerations of them.
static int isDictKeyType(symn type) {
	if (isStringType(type)) {
		return 1;
	}
	if (isEnumType(type) && type->type != NULL) {
		type = type->type;
	}
	if (!isTypename(type) || type->params != NULL) {
		return 0;
	}
	switch (castOf(type)) {
		default:
			return 0;

		case CAST_bit:
		case CAST_i32:
		case CAST_u32:
		case CAST_i64:
		case CAST_u64:
			return 1;
	}
}

/// Append a hidden fixed size array to the storage of the variable: `element name[length]`, see the literals of slices.
static symn dictBackingArray(ccContext ctx, symn ref, const char *name, symn element, size_t length) {
	size_t elementSize = isFixedSizeArray(element) ? element->size : refSize(element);
	symn arr = newSymn(ctx, ATTR_stat | KIND_typ | CAST_arr);
	symn var = newSymn(ctx, KIND_var | CAST_val | (ref->kind & ATTR_mut));

	addLength(ctx, arr, intNode(ctx, length));
	var->file = arr->file = ref->file;
	var->line = arr->line = ref->line;
	var->name = name;

	arr->offs = vmOffset(ctx->rt, arr);
	arr->type = element;
	var->owner = ref;
	var->type = arr;

	var->size = arr->size = length * elementSize;
	var->offs = padOffset(ref->size, 8);
	ref->size = var->offs + var->size;
	return var;
}

/// Reference a member of the variable: `variable.member`.
static astn dictMemberNode(ccContext ctx, symn ref, symn member, int backing) {
	astn node = opNode(ctx, member->type, OPER_dot, lnkNode(ctx, ref), lnkNode(ctx, member));
	if (backing) {
		// FIXME: force ignore indirection of the variable, the hidden arrays are part of its storage
		node->op.lhso->type = ctx->emit_opc;
	}
	node->file = node->op.lhso->file = node->op.rhso->file = ref->file;
	node->line = node->op.lhso->line = node->op.rhso->line = ref->line;
	return node;
}

/// Append the initialization of a member to the list: `member := value;`
static void dictInitMember(ccContext ctx, astn list, astn member, astn value) {
	astn init = opNode(ctx, NULL, INIT_set, member, value);
	init->file = value->file != NULL ? value->file : member->file;
	init->line = value->file != NULL ? value->line : member->line;
	if (typeCheck(ctx, NULL, init, 1) == NULL) {
		error(ctx->rt, init->file, init->line, ERR_INVALID_INITIALIZER, init);
	}
	init->type = ctx->type_vid;
	addTail(list, expand2Statement(ctx, init, 0));
}

/** Expand the literal initializer of a dictionary, the entries are parsed the same way as the values of an enumeration:
 * int d[string] = {a: 3, "b": 1, c}; => {
 *   d.keys[0] = "a"; d.values[0] = 3;
 *   d.keys[1] = "b"; d.values[1] = 1;
 *   d.keys[2] = "c"; d.values[2] = 2;
 *   d = {values: d.values, length: 3, keys: d.keys};
 * }
 * the hidden arrays of the keys and values are appended to the storage of the variable.
 */
static astn expandInitializerDict(ccContext ctx, astn variable, astn initializer, astn list) {
	symn type = variable->type;
	symn valueType = dictValueType(type);
	symn keyType = dictKeyType(type);
	symn ref = linkOf(variable, 0);
	astn entries = initializer->stmt.stmt;

	if (variable->kind != TOKEN_var || ref == NULL || !isVariable(ref) || (isMember(ref) && !isStatic(ref)) || valueType == NULL || keyType == NULL) {
		// non-static members can not expand their size
		error(ctx->rt, variable->file, variable->line, ERR_INVALID_INITIALIZER, variable);
		return NULL;
	}
	if (initializer->stmt.init != NULL) {
		error(ctx->rt, variable->file, variable->line, ERR_INVALID_DICT_SPREAD);
		return initializer;
	}
	if (initializer == list) {
		// the literal is replaced with the statements of the initialization
		initializer->lst.head = initializer->lst.tail = NULL;
	}

	size_t length = 0;
	for (astn prop = entries; prop != NULL; prop = prop->next) {
		length += 1;
	}

	symn valuesRef = type->fields;
	symn lengthRef = valuesRef->next;
	symn keysRef = lengthRef->next;
	astn lengthNode = castTo(ctx, intNode(ctx, length), ctx->type_int);
	lengthNode->file = initializer->file;
	lengthNode->line = initializer->line;
	if (length == 0) {
		// empty dictionary: `{}`
		astn noValues = lnkNode(ctx, ctx->null_ref);
		astn noKeys = lnkNode(ctx, ctx->null_ref);
		noValues->file = noKeys->file = initializer->file;
		noValues->line = noKeys->line = initializer->line;
		dictInitMember(ctx, list, dictMemberNode(ctx, ref, valuesRef, 0), noValues);
		dictInitMember(ctx, list, dictMemberNode(ctx, ref, lengthRef, 0), lengthNode);
		dictInitMember(ctx, list, dictMemberNode(ctx, ref, keysRef, 0), noKeys);
		return list;
	}

	symn values = dictBackingArray(ctx, ref, "values", valueType, length);
	symn keys = dictBackingArray(ctx, ref, "keys", keyType, length);
	dictInitMember(ctx, list, dictMemberNode(ctx, ref, valuesRef, 0), dictMemberNode(ctx, ref, values, 1));
	dictInitMember(ctx, list, dictMemberNode(ctx, ref, lengthRef, 0), lengthNode);
	dictInitMember(ctx, list, dictMemberNode(ctx, ref, keysRef, 0), dictMemberNode(ctx, ref, keys, 1));

	int byName = isStringType(keyType);
	int implicitValues = 0;
	switch (castOf(valueType)) {
		default:
			break;

		case CAST_i32:
		case CAST_u32:
		case CAST_i64:
		case CAST_u64:
			// values can be omitted, as in case of enumerations: `int weekdays[string] = {mon, tue, wed};`
			implicitValues = byName && isTypename(valueType) && !isEnumType(valueType);
			break;
	}

	astn done = NULL;	// keys of the previous entries, to detect duplicates
	int64_t nextValue = 0;
	int64_t index = 0;
	astn next = NULL;
	for (astn prop = entries; prop != NULL; prop = next, index += 1) {
		next = prop->next;
		prop->next = NULL;

		astn key = prop->kind == INIT_set ? prop->op.lhso : prop;
		astn value = prop->kind == INIT_set ? prop->op.rhso : NULL;
		if (key == NULL || (key->kind != TOKEN_var && key->kind != TOKEN_val)) {
			// positional values are not allowed: `{1 + 2, 3}`
			error(ctx->rt, prop->file, prop->line, ERR_INVALID_DICT_KEY, prop);
			continue;
		}

		struct astNode keyValue = {0};
		if (byName) {
			if (key->kind == TOKEN_var) {
				// identifier used as key: `{name: value}` => `{"name": value}`
				astn name = strNode(ctx, key->id.name);
				name->file = key->file;
				name->line = key->line;
				key = name;
			}
			else if (key->type != ctx->type_str) {
				error(ctx->rt, key->file, key->line, ERR_INVALID_DICT_KEY, key);
				continue;
			}
		}
		else {
			// literal or constant: `{404: "not found", Status.ok: "ok"}`
			if (value == NULL || typeCheck(ctx, NULL, key, 1) == NULL || !canAssign(ctx, keyType, key, 0)) {
				error(ctx->rt, key->file, key->line, ERR_INVALID_DICT_KEY, key);
				continue;
			}
			ccKind keyCast = eval(ctx, &keyValue, key);
			if (keyCast != CAST_i64 && keyCast != CAST_bit) {
				error(ctx->rt, key->file, key->line, ERR_INVALID_DICT_KEY, key);
				continue;
			}
		}
		for (astn prev = done; prev != NULL; prev = prev->next) {
			int same = byName ? strcmp(prev->id.name, key->id.name) == 0 : intValue(prev) == intValue(&keyValue);
			if (same) {
				error(ctx->rt, key->file, key->line, ERR_DUPLICATE_DICT_KEY, key);
				break;
			}
		}
		astn seen = byName ? strNode(ctx, key->id.name) : intNode(ctx, intValue(&keyValue));
		seen->next = done;
		done = seen;

		if (value == NULL) {
			if (!implicitValues) {
				error(ctx->rt, key->file, key->line, ERR_INVALID_DICT_VALUE, key);
				continue;
			}
			// the value continues from the previous one
			value = intNode(ctx, nextValue);
			value->file = key->file;
			value->line = key->line;
		}
		else if (implicitValues && value->kind != STMT_beg) {
			struct astNode temp = {0};
			if (typeCheck(ctx, NULL, value, 0) != NULL && eval(ctx, &temp, value) == CAST_i64) {
				nextValue = intValue(&temp);
			}
		}
		nextValue += 1;

		// keys[index] := key;
		astn keyIndex = intNode(ctx, index);
		astn keyElement = opNode(ctx, NULL, OPER_idx, dictMemberNode(ctx, ref, keys, 1), keyIndex);
		keyIndex->file = keyElement->file = key->file;
		keyIndex->line = keyElement->line = key->line;
		dictInitMember(ctx, list, keyElement, key);

		// values[index] := value;
		astn valueIndex = intNode(ctx, index);
		astn valueElement = opNode(ctx, NULL, OPER_idx, dictMemberNode(ctx, ref, values, 1), valueIndex);
		valueIndex->file = valueElement->file = key->file;
		valueIndex->line = valueElement->line = key->line;
		if (value->kind == STMT_beg) {
			// record value: `{origin: {x: 0, y: 0}}`
			if (typeCheck(ctx, NULL, valueElement, 1) != NULL) {
				expandInitializerObj(ctx, valueElement, value, list);
			}
		}
		else {
			dictInitMember(ctx, list, valueElement, value);
		}
	}
	return list;
}

/// Expand the initializer of a member into its own block appended to the list:
/// the expansion may prepend statements, which must not run before the allocation of an object.
static void expandInitializerMember(ccContext ctx, astn member, astn initializer, astn list) {
	astn block = newAstn(ctx, STMT_beg);
	block->type = ctx->type_vid;
	block->file = member->file;
	block->line = member->line;
	expandInitializerObj(ctx, member, initializer, block);
	if (block->lst.head != NULL) {
		addTail(list, expand2Statement(ctx, block, 0));
	}
}

static astn expandInitializerObj(ccContext ctx, astn variable, astn initializer, astn list) {
	dieif(initializer->kind != STMT_beg, ERR_INTERNAL_ERROR);
	if (initializer->type != NULL) {
		// todo: HACK: type of variable may differ from the initializer type, use initializer type (stronger):
		// View views[] = { Button {...}, ... }
		variable->type = initializer->type;
	}
	if (variable->type != NULL && isDictType(variable->type)) {
		// dictionary: `int d[string] = {key: value, ...}`
		return expandInitializerDict(ctx, variable, initializer, list);
	}

	// decode the spread base: {...?}, {...0}, {...instance}, {...{element}}, {...(int i) {...}}
	astn spread = initializer->stmt.init;
	astn spreadCopy = NULL, spreadFill = NULL, spreadGen = NULL;
	int spreadUninit = 0, spreadZero = 0;
	if (spread != NULL) {
		if (spread->kind == OPER_sel) {
			spreadUninit = 1;
		}
		else if (spread->kind == STMT_ret) {
			spreadGen = spread;
		}
		else if (spread->kind == STMT_beg) {
			spreadFill = spread;
		}
		else if (spread->kind == TOKEN_val && spread->type != NULL && spread->cInt == 0
				&& (castOf(spread->type) == CAST_i32 || castOf(spread->type) == CAST_i64
				|| castOf(spread->type) == CAST_u32 || castOf(spread->type) == CAST_u64)) {
			spreadZero = 1;
		}
		else {
			spreadCopy = spread;
		}
	}
	else if (initializer->stmt.stmt == NULL && variable->type != NULL && isFixedSizeArray(variable->type)) {
		// `{}` on a fixed size array: fill every element with the default value, same as `{...{}}`
		symn elem = variable->type->type;
		while (elem != NULL && isFixedSizeArray(elem)) {
			// multidimensional array: the innermost element must have a default value
			elem = elem->type;
		}
		if (elem != NULL && isDefaultInitializable(ctx, elem)) {
			spread = spreadFill = newAstn(ctx, STMT_beg);
			spread->file = initializer->file;
			spread->line = initializer->line;
		}
	}

	// primitive initialized with a single value: `float64 x = {3.14};`
	if (initializer->stmt.stmt != NULL && initializer->stmt.stmt->kind != INIT_set
			&& initializer->stmt.stmt->next == NULL && variable->type != NULL) {
		switch (castOf(variable->type)) {
			default:
				break;

			case CAST_ptr:
			case CAST_obj:
			case CAST_arr:
			case CAST_var: {
				// `{null}`: assign null to the reference itself, not to an element
				astn value = initializer->stmt.stmt;
				if (value->kind != TOKEN_var) {
					break;
				}
				typeCheck(ctx, NULL, value, 0);
				if (linkOf(value, 1) != ctx->null_ref) {
					break;
				}
			}
				// fall through
			case CAST_bit:
			case CAST_i32:
			case CAST_u32:
			case CAST_i64:
			case CAST_u64:
			case CAST_f32:
			case CAST_f64: {
				astn init = opNode(ctx, NULL, INIT_set, variable, initializer->stmt.stmt);
				init->file = variable->file;
				init->line = variable->line;
				typeCheck(ctx, NULL, init, 1);
				init->type = ctx->type_vid;
				initializer->stmt.stmt = NULL;
				addTail(list, expand2Statement(ctx, init, 0));
				return list;
			}
		}
	}

	// translate initialization to assignment
	ssize_t length = 0;
	if (initializer->stmt.stmt != NULL && initializer->stmt.stmt->kind == INIT_set) {
		length = -1;
	}

	astn keys = NULL;
	for (astn init = initializer->stmt.stmt; init != NULL; init = init->next) {
		astn key = NULL;
		astn value = init;
		if (length < 0 && init->kind == INIT_set && init->op.lhso->kind == TOKEN_val) {
			// indexed override: `2: value` => `variable[2] := value;`
			key = init->op.lhso;
			value = init->op.rhso;
			if (initializer->stmt.init == NULL) {
				error(ctx->rt, key->file, key->line, "indexed overrides require a spread base");
			}
			for (astn prev = keys; prev != NULL; prev = prev->next) {
				if (prev->kind == TOKEN_val && intValue(prev) == intValue(key)) {
					error(ctx->rt, key->file, key->line, "duplicate index in initializer: %t", key);
				}
			}
			init->op.lhso = opNode(ctx, NULL, OPER_idx, variable, key);
			init->op.lhso->file = key->file;
			init->op.lhso->line = key->line;
		}
		else if (length < 0 && init->kind == INIT_set) {
			// `key: value` => `variable.key := value;`
			key = init->op.lhso;
			value = init->op.rhso;
			init->op.lhso = opNode(ctx, NULL, OPER_dot, variable, key);
			if (!typeCheck(ctx, initializer->type, init->op.lhso, 0)) {
				// HACK: type of variable may differ from the initializer type:
				// object view = Button{ ... };
				typeCheck(ctx, initializer->type, key, 1);
			}
			init->op.lhso->file = key->file;
			init->op.lhso->line = key->line;
		} else {
			// `value` => `variable[i] := value;`
			key = intNode(ctx, length);
			key->file = value->file;
			key->line = value->line;

			key = opNode(ctx, NULL, OPER_idx, variable, key);
			key->file = value->file;
			key->line = value->line;

			init = opNode(ctx, NULL, INIT_set, key, value);
			init->file = value->file;
			init->line = value->line;
			init->next = value->next;
			length += 1;
		}

		if (value->kind == STMT_beg) {
			// lookup key
			if (typeCheck(ctx, NULL, init->op.lhso, 1) != NULL) {
				expandInitializerObj(ctx, init->op.lhso, value, list);
			}
			init->op.rhso = init->op.lhso;
		} else {
			addTail(list, expand2Statement(ctx, init, 0));

			// type check assignment
			symn field = NULL;
			if (typeCheck(ctx, NULL, init, 1) != NULL) {
				field = linkOf(key, 1);
			}
			if (field != NULL && !canAssign(ctx, field, value, 0)) {
				error(ctx->rt, init->file, init->line, ERR_INVALID_INITIALIZER, init);
			}
			if (field != NULL && isStatic(field)) {
				error(ctx->rt, init->file, init->line, ERR_INVALID_STATIC_FIELD_INIT, init);
			}
			init->type = ctx->type_vid;
		}

		key->next = keys;
		keys = key;
	}

	symn type = variable->type;
	if (spread != NULL && isArrayType(type)) {
		if (length > 0) {
			error(ctx->rt, initializer->file, initializer->line, "positional values can not be mixed with a spread base, use indexed overrides");
			return initializer;
		}

		symn len = type->fields;
		if (len == NULL || len == ctx->length_ref || !isStatic(len) || len->init == NULL) {
			error(ctx->rt, initializer->file, initializer->line, "spread base requires a fixed size array");
			return initializer;
		}
		int64_t count = intValue(len->init);
		symn elem = type->type;

		// validate the indexed overrides
		for (astn key = keys; key != NULL; key = key->next) {
			if (key->kind != TOKEN_val) {
				continue;
			}
			if (intValue(key) < 0 || intValue(key) >= count) {
				error(ctx->rt, key->file, key->line, "index out of bounds in initializer: %t", key);
			}
		}

		if (spreadUninit) {
			// {...?, overrides}: only the overrides are written
			return list;
		}

		if (spreadGen != NULL) {
			// generator: seeds are written first, then the loop covers the remaining indices
			symn def = spreadGen->ret.func;
			symn res = def->params;		// .result
			symn prm = res != NULL ? res->next : NULL;
			if (def->init == NULL || prm == NULL) {
				error(ctx->rt, spreadGen->file, spreadGen->line, ERR_INVALID_INITIALIZER, initializer);
				return initializer;
			}

			// the overrides must seed a contiguous prefix: [0 .. seeds)
			int64_t seeds = 0;
			for (astn key = keys; key != NULL; key = key->next) {
				if (key->kind == TOKEN_val) {
					seeds += 1;
				}
			}
			for (astn key = keys; key != NULL; key = key->next) {
				if (key->kind == TOKEN_val && intValue(key) >= seeds) {
					error(ctx->rt, key->file, key->line, "generator overrides must seed a contiguous prefix from index 0");
					return initializer;
				}
			}

			// hidden index variable of the lowered loop
			symn idx = newSymn(ctx, KIND_var | ATTR_mut | CAST_i32);
			astn idxDecl = lnkNode(ctx, idx);
			idx->name = tag_name_temp;
			idx->type = prm->type != NULL ? prm->type : ctx->type_int;
			idx->size = idx->type->size;
			idx->init = intNode(ctx, seeds);
			idx->unit = ctx->unit;
			idx->file = variable->file;
			idx->line = variable->line;
			idx->tag = idxDecl;
			idxDecl->type = idx->type;
			idxDecl->file = variable->file;
			idxDecl->line = variable->line;

			// call: def(idx)
			astn call = opNode(ctx, NULL, OPER_fnc, lnkNode(ctx, def), lnkNode(ctx, idx));
			call->file = variable->file;
			call->line = variable->line;

			// variable[idx] := def(idx)
			astn elemAt = opNode(ctx, NULL, OPER_idx, variable, lnkNode(ctx, idx));
			astn assign = opNode(ctx, NULL, INIT_set, elemAt, call);
			assign->file = elemAt->file = variable->file;
			assign->line = elemAt->line = variable->line;
			if (typeCheck(ctx, NULL, assign, 1) == NULL) {
				error(ctx->rt, spreadGen->file, spreadGen->line, ERR_INVALID_INITIALIZER, initializer);
				return initializer;
			}
			assign->type = ctx->type_vid;

			astn test = opNode(ctx, NULL, OPER_clt, lnkNode(ctx, idx), intNode(ctx, count));
			astn inc = opNode(ctx, NULL, OPER_add, lnkNode(ctx, idx), intNode(ctx, 1));
			astn step = opNode(ctx, NULL, ASGN_set, lnkNode(ctx, idx), inc);
			test->file = inc->file = step->file = variable->file;
			test->line = inc->line = step->line = variable->line;
			test->type = typeCheck(ctx, NULL, test, 1);
			step->type = typeCheck(ctx, NULL, step, 1);

			astn loop = newAstn(ctx, STMT_for);
			loop->type = ctx->type_vid;
			loop->file = variable->file;
			loop->line = variable->line;
			loop->stmt.test = test;
			loop->stmt.step = step;
			loop->stmt.stmt = expand2Statement(ctx, assign, 0);

			astn block = newAstn(ctx, STMT_beg);
			block->type = ctx->type_vid;
			block->file = variable->file;
			block->line = variable->line;
			block->stmt.stmt = idxDecl;
			idxDecl->next = loop;

			// after the seed overrides, so already-initialized elements are readable
			addTail(list, expand2Statement(ctx, block, 0));
			return list;
		}

		// hidden index variable of the lowered loop
		symn idx = newSymn(ctx, KIND_var | ATTR_mut | CAST_i32);
		astn idxDecl = lnkNode(ctx, idx);
		idx->name = tag_name_temp;
		idx->type = ctx->type_int;
		idx->size = ctx->type_int->size;
		idx->init = intNode(ctx, 0);
		idx->unit = ctx->unit;
		idx->file = variable->file;
		idx->line = variable->line;
		idx->tag = idxDecl;
		idxDecl->type = ctx->type_int;
		idxDecl->file = variable->file;
		idxDecl->line = variable->line;

		astn decls = idxDecl;
		astn rhs = NULL;
		astn sub = NULL;
		if ((spreadZero || spreadFill != NULL) && isFixedSizeArray(elem)) {
			// nested fixed size array: arrays are not assignable, initialize every element in place
			sub = spreadFill;
			if (sub == NULL) {
				sub = newAstn(ctx, STMT_beg);
				sub->stmt.init = spread;
			}
		}
		else if (spreadZero || spreadFill != NULL) {
			// fill: evaluate the element once, then copy it to every element
			astn fillInit = spreadFill;
			if (fillInit == NULL) {
				// {...0}: fill with the zero initialized element
				fillInit = newAstn(ctx, STMT_beg);
				fillInit->stmt.init = spread;
			}
			symn tmp = newSymn(ctx, KIND_var | ATTR_mut | refCast(elem));
			astn tmpDecl = lnkNode(ctx, tmp);
			tmp->name = tag_name_temp;
			tmp->type = elem;
			tmp->size = refSize(elem);
			tmp->unit = ctx->unit;
			tmp->file = variable->file;
			tmp->line = variable->line;
			tmp->tag = tmpDecl;
			tmpDecl->type = elem;
			tmpDecl->file = variable->file;
			tmpDecl->line = variable->line;
			tmp->init = expandInitializer(ctx, tmp, fillInit);

			tmpDecl->next = idxDecl;
			decls = tmpDecl;
			rhs = lnkNode(ctx, tmp);
		}
		else if (spreadCopy != NULL) {
			// copy: variable[.index] := source[.index];
			symn srcType = typeCheck(ctx, NULL, spreadCopy, 1);
			if (srcType == NULL || !isArrayType(srcType)) {
				error(ctx->rt, spreadCopy->file, spreadCopy->line, ERR_INVALID_INITIALIZER, spreadCopy);
				return initializer;
			}
			symn srcLen = srcType->fields;
			if (srcLen != NULL && srcLen != ctx->length_ref && isStatic(srcLen) && srcLen->init != NULL) {
				if (intValue(srcLen->init) != count) {
					error(ctx->rt, spreadCopy->file, spreadCopy->line, "the copied array must have the same length: %t", spreadCopy);
					return initializer;
				}
			}
			// todo: runtime length check for slices
			rhs = opNode(ctx, NULL, OPER_idx, spreadCopy, lnkNode(ctx, idx));
			rhs->file = spreadCopy->file;
			rhs->line = spreadCopy->line;
			if (isFixedSizeArray(elem)) {
				// nested fixed size array: variable[.index] := {...source[.index]};
				sub = newAstn(ctx, STMT_beg);
				sub->stmt.init = rhs;
			}
		}
		else {
			error(ctx->rt, initializer->file, initializer->line, ERR_INVALID_INITIALIZER, initializer);
			return initializer;
		}

		// for (<element>, <index>; .index < count; .index += 1) variable[.index] := <element>;
		astn elemAt = opNode(ctx, NULL, OPER_idx, variable, lnkNode(ctx, idx));
		astn assign = NULL;
		elemAt->file = variable->file;
		elemAt->line = variable->line;
		if (sub != NULL) {
			// { variable[.index] := {<sub initializer>}; }
			if (typeCheck(ctx, NULL, elemAt, 1) == NULL) {
				error(ctx->rt, variable->file, variable->line, ERR_INVALID_INITIALIZER, initializer);
				return initializer;
			}
			sub->type = elem;
			sub->file = variable->file;
			sub->line = variable->line;
			assign = newAstn(ctx, STMT_beg);
			assign->type = ctx->type_vid;
			assign->file = variable->file;
			assign->line = variable->line;
			expandInitializerObj(ctx, elemAt, sub, assign);
		}
		else {
			assign = opNode(ctx, NULL, INIT_set, elemAt, rhs);
			assign->file = variable->file;
			assign->line = variable->line;
			if (typeCheck(ctx, NULL, assign, 1) == NULL) {
				error(ctx->rt, variable->file, variable->line, ERR_INVALID_INITIALIZER, initializer);
				return initializer;
			}
			assign->type = ctx->type_vid;
		}

		astn test = opNode(ctx, NULL, OPER_clt, lnkNode(ctx, idx), intNode(ctx, count));
		astn inc = opNode(ctx, NULL, OPER_add, lnkNode(ctx, idx), intNode(ctx, 1));
		astn step = opNode(ctx, NULL, ASGN_set, lnkNode(ctx, idx), inc);
		inc->file = variable->file;
		inc->line = variable->line;
		test->file = step->file = variable->file;
		test->line = step->line = variable->line;
		test->type = typeCheck(ctx, NULL, test, 1);
		step->type = typeCheck(ctx, NULL, step, 1);

		astn loop = newAstn(ctx, STMT_for);
		loop->type = ctx->type_vid;
		loop->file = variable->file;
		loop->line = variable->line;
		loop->stmt.test = test;
		loop->stmt.step = step;
		loop->stmt.stmt = assign;

		// { <declarations>; for (; .index < count; ...) ...; }
		// wrapped in a statement, so the hidden locals are dropped at the end
		astn block = newAstn(ctx, STMT_beg);
		block->type = ctx->type_vid;
		block->file = variable->file;
		block->line = variable->line;
		block->stmt.stmt = decls;
		for (astn last = decls; last != NULL; last = last->next) {
			if (last->next == NULL) {
				last->next = loop;
				break;
			}
		}

		// the loop must run before the indexed overrides
		addHead(list, expand2Statement(ctx, block, 0));
		return list;
	}
	if (spreadFill != NULL) {
		error(ctx->rt, spreadFill->file, spreadFill->line, "fill base is valid only for array initializers");
		return initializer;
	}
	if (spreadGen != NULL) {
		error(ctx->rt, spreadGen->file, spreadGen->line, "generator base is valid only for array initializers");
		return initializer;
	}
	if (isArrayType(type)) {
		symn len = type->fields;
		if (len == NULL || len == ctx->length_ref) {
			symn ref = linkOf(variable, 0);
			if (variable->kind != TOKEN_var || (isMember(ref) && !isStatic(ref))) {
				// non-static members can not expand their size, raise error, that this is not possible yet
				error(ctx->rt, variable->file, variable->line, ERR_INVALID_INITIALIZER, variable);
				return NULL;
			}

			// if slice or pointer is initialized with a literal,
			// create a fixed size array from the literal,
			// then assign it to the slice or pointer
			size_t initSize = length * refSize(type->type);
			symn arr = newSymn(ctx, ATTR_stat | KIND_typ | CAST_arr);
			symn var = newSymn(ctx, KIND_var | CAST_val | (ref->kind & ATTR_mut));

			addLength(ctx, arr, intNode(ctx, length));
			var->file = arr->file = variable->file;
			var->line = arr->line = variable->line;
			var->name = "init";

			arr->type = type->type;
			var->owner = ref;
			var->type = arr;

			var->size = arr->size = initSize;
			var->offs = ref->size;
			ref->size += initSize;

			// slice = slice.array
			astn arrArr = opNode(ctx, var->type, OPER_dot, lnkNode(ctx, ref), lnkNode(ctx, var));
			astn setLen = opNode(ctx, ctx->type_vid, INIT_set, lnkNode(ctx, ref), arrArr);
			arrArr->op.lhso->type = ctx->emit_opc;	// FIXME: force ignore indirection of slice
			setLen->file = arrArr->file = ref->file;
			setLen->line = arrArr->line = ref->line;
			addHead(list, setLen);

			// for better performance initialize the fixed size array
			// slice[0] = 42 => slice.array[0] = 42
			*variable = *arrArr;
		}
		else if (length > intValue(len->init)) {
			error(ctx->rt, variable->file, variable->line, ERR_INVALID_ARRAY_VALUES, len->init);
		}
	}

	// spread copy base: `variable := instance;` as the first statement (after allocation)
	if (spreadCopy != NULL) {
		if (isObjectType(type)) {
			// todo: allocate + member-wise copy
			error(ctx->rt, spreadCopy->file, spreadCopy->line, "spread copy of object types is not implemented yet");
			return initializer;
		}
		astn init = opNode(ctx, NULL, INIT_set, variable, spreadCopy);
		init->file = spreadCopy->file;
		init->line = spreadCopy->line;
		if (typeCheck(ctx, NULL, init, 1) == NULL) {
			error(ctx->rt, init->file, init->line, ERR_INVALID_INITIALIZER, init);
			return initializer;
		}
		symn ref = linkOf(variable, 1);
		if (ref != NULL && !canAssign(ctx, ref, spreadCopy, 0)) {
			error(ctx->rt, init->file, init->line, ERR_INVALID_INITIALIZER, init);
			return initializer;
		}
		init->type = ctx->type_vid;
		addHead(list, expand2Statement(ctx, init, 0));
	}

	// if variable is instance of object then allocate it
	if (isObjectType(type)) {
		if (ctx->libc_new == NULL) {
			error(ctx->rt, variable->file, variable->line, "Failed to allocate variable `%t` allocator not found or disabled", variable);
			return initializer;
		}

		astn new = lnkNode(ctx, ctx->libc_new);
		astn arg = lnkNode(ctx, type);
		if (isEnumTableAst(variable) && ctx->libc_ini != NULL) {
			// values of an enumeration are instantiated in the read only memory: `object.init(type, memory)`
			// the memory is reserved when the code is generated, when the size of the type is known
			astn memory = newAstn(ctx, TOKEN_opc);
			memory->type = ctx->type_ptr;
			memory->opc.code = opc_lref;
			memory->opc.args = 0;
			new = lnkNode(ctx, ctx->libc_ini);
			arg = argNode(ctx, arg, memory);
		}
		astn call = opNode(ctx, type, OPER_fnc, new, arg);
		call->file = arg->file = new->file = initializer->file;
		call->line = arg->line = new->line = initializer->line;

		astn init = opNode(ctx, ctx->type_vid, INIT_set, variable, call);
		init->file = variable->file;
		init->line = variable->line;

		// make allocation the first statement
		addHead(list, expand2Statement(ctx, init, 0));
	}

	if (spreadUninit || spreadCopy != NULL) {
		// {...?, overrides}: the rest stays uninitialized
		// {...instance, overrides}: all fields are covered by the copy
		return list;
	}

	// primitives have no fields to initialize: {} => default value, {...0} => zero
	switch (castOf(type)) {
		default:
			break;

		case CAST_bit:
		case CAST_i32:
		case CAST_u32:
		case CAST_i64:
		case CAST_u64:
		case CAST_f32:
		case CAST_f64: {
			if (keys != NULL) {
				break;
			}
			astn defInit = type->init;
			if (spreadZero || defInit == NULL) {
				defInit = intNode(ctx, 0);
			}
			astn init = opNode(ctx, NULL, INIT_set, variable, defInit);
			init->file = variable->file;
			init->line = variable->line;
			typeCheck(ctx, NULL, init, 1);
			init->type = ctx->type_vid;
			addTail(list, expand2Statement(ctx, init, 0));
			return list;
		}
	}

	// add default initializer of uninitialized fields
	int unionZeroed = 0;
	int unionFields = 0;
	// members of an object are after the type reference, the offsets are missing while the type is declared
	size_t unionInitSize = isObjectType(type) ? 0 : type->size;
	for (symn field = type->fields; field; field = field->next) {
		if (isStatic(field)) {
			continue;
		}
		if (field->offs != 0) {
			unionInitSize = 0;
			break;
		}
		dieif(unionInitSize != 0 && unionInitSize < field->size, ERR_INTERNAL_ERROR);
		unionFields += 1;
	}
	if (unionFields < 2) {
		// a record with a single member is not a union, even if its member is at offset 0
		unionInitSize = 0;
	}
	for (symn field = type->fields; field; field = field->next) {
		if (isStatic(field)) {
			continue;
		}
		int initialized = 0;
		// check if last usage is from the current initialization
		for (astn key = keys; key; key = key->next) {
			if (field->use == key) {
				initialized = 1;
				break;
			}
		}

		int zeroUnion = 0;
		if (initialized || unionInitSize > 0) {
			if (initialized && field->size < unionInitSize) {
				warn(ctx->rt, variable->file, variable->line, ERR_UNINITIALIZED_PARTIAL, linkOf(variable, 0), field);
			}
			if (!spreadZero || initialized || unionZeroed || field->size != unionInitSize) {
				continue;
			}
			// {...0} on a union: zero only the largest member, before the overrides
			zeroUnion = unionZeroed = 1;
		}

		if (field->name != NULL && *field->name == '.') {
			// no need to initialize hidden internal fields (.result, .type)
			continue;
		}
		if (field == ctx->length_ref) {
			// no need to initialize length field of a slice
			continue;
		}

		astn defInit = NULL;
		if (spreadZero) {
			// {...0}: zero the member, bypassing the default initializers
			switch (castOf(field)) {
				case CAST_obj:
					if (!isOptional(field)) {
						error(ctx->rt, variable->file, variable->line, ERR_UNINITIALIZED_MEMBER, linkOf(variable, 0), field);
						continue;
					}
					defInit = lnkNode(ctx, ctx->null_ref);
					break;

				case CAST_ptr:
				case CAST_arr:
				case CAST_var:
					defInit = lnkNode(ctx, ctx->null_ref);
					break;

				case CAST_val: {
					// zero a nested record recursively
					astn fld = opNode(ctx, NULL, OPER_dot, variable, lnkNode(ctx, field));
					fld->file = variable->file;
					fld->line = variable->line;
					astn sub = newAstn(ctx, STMT_beg);
					sub->stmt.init = spread;
					sub->type = field->type;
					if (typeCheck(ctx, NULL, fld, 1) != NULL) {
						expandInitializerMember(ctx, fld, sub, list);
					}
					continue;
				}

				default:
					defInit = intNode(ctx, 0);
					break;
			}
		}
		else {
			defInit = field->init;
			for (symn ovr = type->fields; ovr != NULL; ovr = ovr->next) {
				if (field->tag == ovr->tag) {
					continue;
				}
				if (field != ovr->override) {
					continue;
				}
				if (ovr->init != NULL) {
					defInit = lnkNode(ctx, ovr);
					break;
				}
			}

			if (defInit == NULL && isMutable(field) && isMutableVar(variable)) {
				// only assignable members can be initialized with default type initializer.
				defInit = field->type->init;
			}

			if (defInit == NULL && castOf(field) == CAST_val && !isArrayType(field->type)
					&& isDefaultInitializable(ctx, field->type)) {
				// nested record with default initializers: expand recursively
				astn fld = opNode(ctx, NULL, OPER_dot, variable, lnkNode(ctx, field));
				fld->file = variable->file;
				fld->line = variable->line;
				astn sub = newAstn(ctx, STMT_beg);
				sub->type = field->type;
				if (typeCheck(ctx, NULL, fld, 1) != NULL) {
					expandInitializerMember(ctx, fld, sub, list);
				}
				continue;
			}

			if (defInit == NULL) {
				if (isFixedSizeArray(field->type)) {
					warn(ctx->rt, variable->file, variable->line, ERR_UNINITIALIZED_MEMBER, linkOf(variable, 0), field);
					continue;
				}
				error(ctx->rt, variable->file, variable->line, ERR_UNINITIALIZED_MEMBER, linkOf(variable, 0), field);
				continue;
			}

			if (defInit == field->init) {
				debug(ctx->rt, variable->file, variable->line, WARN_USING_DEF_FIELD_INITIALIZER, field, defInit);
			} else {
				debug(ctx->rt, variable->file, variable->line, WARN_USING_DEF_TYPE_INITIALIZER, field, defInit);
			}
		}

		astn fld = opNode(ctx, NULL, OPER_dot, variable, lnkNode(ctx, field));
		if (defInit != NULL && defInit == field->init && isFixedSizeArray(field->type) && linkOf(defInit, 0) != NULL) {
			// default initializer of a fixed size array member: copy the elements: `variable.member := {...value};`
			astn sub = newAstn(ctx, STMT_beg);
			sub->stmt.init = lnkNode(ctx, linkOf(defInit, 0));
			sub->stmt.init->file = fld->file = variable->file;
			sub->stmt.init->line = fld->line = variable->line;
			sub->type = field->type;
			if (typeCheck(ctx, NULL, fld, 1) != NULL) {
				expandInitializerMember(ctx, fld, sub, list);
			}
			continue;
		}
		astn init = opNode(ctx, NULL, INIT_set, fld, defInit);
		init->file = fld->file = variable->file;
		init->line = fld->line = variable->line;

		if (zeroUnion) {
			// must run before the overrides of the union members
			addHead(list, expand2Statement(ctx, init, 0));
		} else {
			addTail(list, expand2Statement(ctx, init, 0));
		}

		typeCheck(ctx, NULL, init, 1);
		init->type = ctx->type_vid;
	}
	return list;
}

/** Expand literal initializer to initializer statement
 * complex c = {re: 5, im: 6}; => { c.re = 5; c.im = 6; };
 * int ar[3] = {1, 2, 3}; => { ar[0] = 1; ar[1] = 2; ar[2] = 3; };
 * int ar[string] = {a: 3, "b": 1}; => see expandInitializerDict
 */
static astn expandInitializer(ccContext ctx, symn variable, astn initializer) {
	dieif(initializer->kind != STMT_beg, ERR_INTERNAL_ERROR);
	dieif(initializer->lst.tail != NULL, ERR_INTERNAL_ERROR);
	if (initializer->type == NULL) {
		// initializer type is not specified, use from declaration
		initializer->type = variable->type;
	}
	if (!canAssign(ctx, variable, initializer, 0)) {
		error(ctx->rt, variable->file, variable->line, ERR_INVALID_VALUE_ASSIGN, variable, initializer);
		return initializer;
	}

	// todo: replace variable type from initializer for lookup, then revert it
	// this is done for .result parameter: `View getButton() { return Button {...}; }
	symn type = variable->type;
	if (initializer->type != NULL) {
		variable->type = initializer->type;
	}
	astn varNode = lnkNode(ctx, variable);
	varNode->file = variable->file;
	varNode->line = variable->line;
	astn result = expandInitializerObj(ctx, varNode, initializer, initializer);
	variable->type = type;
	return result;
}
//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ Parser
static astn statement_list(ccContext ctx);
static astn statement(ccContext ctx, astn docNode);
static astn declaration(ccContext ctx, ccKind attr, astn *args, const char *doc);

/** Parse qualifiers.
 * @param ctx Compiler context.
 * @return Qualifiers.
 */
static ccKind qualifier(ccContext ctx) {
	if (skipToken(ctx, STATIC_kwd, 0)) {
		return ATTR_stat;
	}
	return 0;
}

/**
 * Parse expression.
 * @param ctx Compiler context.
 * @return root of the expression tree.
 */
static astn expression(ccContext ctx, int comma) {
	astn buff[maxTokenCount], *const base = buff + maxTokenCount;
	astn *ptr, ast, prev = NULL;
	astn *postfix = buff;			// postfix form of expression
	astn *stack = base;				// precedence stack
	char sym[maxTokenCount];		// symbol stack {, [, (, ?
	int unary = 1;					// start in unary mode
	int level = 0;					// precedence and top of symbol stack

	sym[level] = 0;

	// parse expression using Shunting-yard algorithm
	while ((ast = nextToken(ctx, TOKEN_any, 0))) {
		int l2r, precedence = level << 4;

		// statement tokens are not allowed in expressions
		if (ast->kind >= STMT_beg && ast->kind <= STMT_end) {
			backToken(ctx, ast);
			break;
		}

		switch (ast->kind) {
			default:
				// operator
				if (token_tbl[ast->kind].args > 0) {
					if (unary) {
						error(ctx->rt, ast->file, ast->line, ERR_SYNTAX_ERR_BEFORE, ast);
						*postfix++ = NULL;
					}
					unary = 1;
					goto tok_operator;
				}

				// literal, variable or keyword
				if (!unary) {
					backToken(ctx, ast);
					ast = NULL;
					break;
				}
				*postfix++ = ast;
				unary = 0;
				break;

			tok_operator:
				precedence |= token_tbl[ast->kind].type & 0x0f;
				l2r = token_tbl[ast->kind].type & 0x10;
				ast->op.prec = precedence;
				while (stack < base) {
					// associates left to right
					if (l2r && (*stack)->op.prec <= ast->op.prec) {
						break;
					}
					if ((*stack)->op.prec < ast->op.prec) {
						break;
					}
					*postfix++ = *stack++;
				}
				if (ast->kind != STMT_end) {
					*--stack = ast;
				}
				break;

			case OPER_fnc:			// '('
				if (unary) {		// a * (3 - b)
					*postfix++ = NULL;
				}
				sym[++level] = '(';
				unary = 1;
				goto tok_operator;

			case OPER_idx:			// '['
				if (unary) {		// x + [ptr]
					*postfix++ = NULL;
				}
				sym[++level] = '[';
				unary = 1;
				goto tok_operator;

			case OPER_sel:		// '?'
				if (unary) {
					error(ctx->rt, ast->file, ast->line, ERR_SYNTAX_ERR_BEFORE, ast);
					*postfix++ = 0;
				}
				sym[++level] = '?';
				unary = 1;
				goto tok_operator;

			case RIGHT_par:			// ')'
				if (unary && prev && prev->kind == OPER_fnc) {
					*postfix++ = NULL;
					unary = 0;
				}
				if (unary || (level > 0 && sym[level] != '(')) {
					error(ctx->rt, ast->file, ast->line, ERR_SYNTAX_ERR_BEFORE, ast);
					break;
				}
				if (level <= 0) {
					backToken(ctx, ast);
					ast = NULL;
					break;
				}
				ast->kind = STMT_end;
				level -= 1;
				unary = 0;
				goto tok_operator;

			case RIGHT_sqr:			// ']'
				if (unary && prev && prev->kind == OPER_idx) {
					*postfix++ = NULL;
					unary = 0;
				}
				if (unary || (level > 0 && sym[level] != '[')) {
					error(ctx->rt, ast->file, ast->line, ERR_SYNTAX_ERR_BEFORE, ast);
					break;
				}
				if (level <= 0) {
					backToken(ctx, ast);
					ast = NULL;
					break;
				}
				ast->kind = STMT_end;
				level -= 1;
				unary = 0;
				goto tok_operator;

			case OPER_cln:		// ':'
				if (unary || (level > 0 && sym[level] != '?')) {
					error(ctx->rt, ast->file, ast->line, ERR_SYNTAX_ERR_BEFORE, ast);
					break;
				}
				if (level <= 0) {
					backToken(ctx, ast);
					ast = NULL;
					break;
				}
				level -= 1;
				unary = 1;
				precedence = level << 4;
				goto tok_operator;

			case OPER_add:		// '+'
				if (unary) {
					ast->kind = OPER_pls;
				}
				unary = 1;
				goto tok_operator;

			case OPER_sub:		// '-'
				if (unary) {
					ast->kind = OPER_mns;
				}
				unary = 1;
				goto tok_operator;

			case OPER_and:		// '&'
				if (unary) {
					ast->kind = OPER_adr;
				}
				unary = 1;
				goto tok_operator;

			case OPER_not:		// '!'
			case OPER_cmt:		// '~'
				if (!unary) {
					error(ctx->rt, ast->file, ast->line, ERR_SYNTAX_ERR_BEFORE, ast);
				}
				unary = 1;
				goto tok_operator;

			case PNCT_dot3:		// '...'
				if (unary) {
					// prefix use: `a[...end]` slice, `f(...args)` spread
					*postfix++ = NULL;
				}
				unary = 1;
				goto tok_operator;

			case OPER_com:		// ','
				if (comma && level <= 0) {
					backToken(ctx, ast);
					ast = NULL;
					break;
				}
				if (unary) {
					error(ctx->rt, ast->file, ast->line, ERR_SYNTAX_ERR_BEFORE, ast);
					*postfix++ = NULL;
				}
				unary = 1;
				goto tok_operator;
		}

		if (postfix >= stack) {
			error(ctx->rt, ctx->file, ctx->line, ERR_EXPR_TOO_COMPLEX);
			return NULL;
		}

		if (ast == NULL) {
			break;
		}

		prev = ast;
	}

	// expression is not finished: `3 + ` or `(2 + 3`
	if (unary || level > 0) {
		char *expected = "expression";
		if (level > 0) {
			switch (sym[level]) {
				default:
					fatal(ERR_INTERNAL_ERROR);
					return NULL;
				case '(':
					expected = "')'";
					break;
				case '[':
					expected = "']'";
					break;
				case '?':
					expected = "':'";
					break;
			}
		}
		const char *file = ctx->file;
		int line = ctx->line;
		if (ast == NULL) {
			ast = peekToken(ctx, TOKEN_any);
		}
		if (ast != NULL) {
			file = ast->file;
			line = ast->line;
		}
		error(ctx->rt, file, line, ERR_EXPECTED_BEFORE_TOK, expected, peekToken(ctx, TOKEN_any));
		return NULL;
	}

	// flush operators left on precedence stack
	while (stack < base) {
		*postfix++ = *stack++;
	}

	// build the abstract syntax tree from the postfix form
	for (ptr = buff; ptr < postfix; ++ptr) {
		ast = *ptr;

		if (ast == NULL) {
			*--stack = ast;
			continue;
		}

		int args = token_tbl[ast->kind].args;
		switch (args) {
			default:
				fatal(ERR_INTERNAL_ERROR);
				return NULL;

			case 2:
				ast->op.lhso = stack[1];
				// fall through
			case 1:
				ast->op.rhso = stack[0];
				// fall through
			case 0:
				break;
		}
		// check for stack underflow
		if ((stack += args) > base) {
			fatal(ERR_INTERNAL_ERROR);
			return NULL;
		}
		*--stack = expandAssignment(ctx, ast);
	}

	// stack must contain a single root element
	if (stack != base - 1) {
		fatal(ERR_INTERNAL_ERROR);
		return NULL;
	}

	return *stack;
}

/** Parse initializer value, object, and array literals.
 * @param ctx Compiler context.
 * @param variable The initialized variable (if known), for generator element types.
 * @return The initializer expression.
 */
static astn initializer(ccContext ctx, symn variable) {
	astn ast = peekToken(ctx, STMT_beg) ? NULL : expression(ctx, 1);
	symn type = NULL;
	if (ast != NULL) {
		if (typeCheck(ctx, NULL, ast, 0) && isTypeExpr(ast)) {
			type = linkOf(ast, 1);
		}
	}

	if (!skipToken(ctx, STMT_beg, 0)) {	// '{'
		// initializer is an expression
		return ast;
	}

	astn spread = NULL;
	if (skipToken(ctx, PNCT_dot3, 0)) {
		// spread base: {...?}, {...0}, {...instance}, {...{element}}, {...(int i) {...}}
		if (skipToken(ctx, OPER_sel, 0)) {
			// undefined base: {...?} or {...?, overrides}
			spread = newAstn(ctx, OPER_sel);
			spread->type = ctx->type_vid;
		}
		else if (peekToken(ctx, STMT_beg)) {
			// fill base: {...{element-init}, overrides}
			spread = initializer(ctx, NULL);
		}
		else if (peekToken(ctx, OPER_fnc) || peekToken(ctx, OPER_not)) {
			// generator base: {...(int i) { ... return element; }, overrides}
			// pure generator, evaluated at compile time: {...!(int i) { ... return element; }, overrides}
			astn pure = nextToken(ctx, OPER_not, 0);
			astn par = nextToken(ctx, OPER_fnc, 0);
			astn typ = par != NULL ? nextToken(ctx, TOKEN_var, 0) : NULL;
			astn nam = typ != NULL ? nextToken(ctx, TOKEN_var, 0) : NULL;
			astn rpar = nam != NULL ? nextToken(ctx, RIGHT_par, 0) : NULL;
			if (rpar == NULL || !peekToken(ctx, STMT_beg)) {
				// not a generator: parse as a copy expression: {...(expr), overrides}, {...!(expr), overrides}
				if (rpar != NULL) {
					backToken(ctx, rpar);
				}
				if (nam != NULL) {
					backToken(ctx, nam);
				}
				if (typ != NULL) {
					backToken(ctx, typ);
				}
				if (par != NULL) {
					backToken(ctx, par);
				}
				if (pure != NULL) {
					backToken(ctx, pure);
				}
				spread = expression(ctx, 1);
			}
			else {
				symn elem = NULL;
				if (variable != NULL && variable->type != NULL && isFixedSizeArray(variable->type)) {
					elem = variable->type->type;
				}
				if (elem == NULL) {
					error(ctx->rt, par->file, par->line, "generator initializer requires a fixed size array");
					elem = ctx->type_int;
				}

				typ->type = typeCheck(ctx, NULL, typ, 1);
				symn ptype = linkOf(typ, 1);
				switch (ptype != NULL ? castOf(ptype) : CAST_any) {
					default:
						error(ctx->rt, typ->file, typ->line, "the generator index parameter must be an integer");
						ptype = ctx->type_int;
						break;

					case CAST_i32:
					case CAST_u32:
					case CAST_i64:
					case CAST_u64:
						break;
				}

				enter(ctx, par, NULL);
				symn res = install(ctx, tag_name_result, KIND_var | ATTR_mut | refCast(elem), 0, elem, elem->init);
				symn idx = install(ctx, nam->id.name, KIND_var | ATTR_mut | refCast(ptype), 0, ptype, NULL);
				res->unit = idx->unit = ctx->unit;
				res->file = idx->file = nam->file;
				res->line = idx->line = nam->line;
				symn params = leave(ctx, KIND_fun, vm_stk_align, 0, NULL, NULL);

				// install into current scope like a nested static function declaration
				symn def = install(ctx, tag_name_temp, KIND_fun, 0, ctx->type_fun, NULL);
				def->params = params;
				def->fields = params;	// enable parameter lookup
				def->unit = ctx->unit;
				def->file = par->file;
				def->line = par->line;
				def->tag = lnkNode(ctx, def);

				enter(ctx, par, def);
				def->init = statement(ctx, NULL);
				if (def->init == NULL) {
					def->init = newAstn(ctx, STMT_beg);
					def->init->type = ctx->type_vid;
				}
				leave(ctx, KIND_def, -1, 0, NULL, NULL);

				// mark as static and disable parameter lookup (same as normal functions)
				def->kind |= ATTR_stat;
				def->kind &= ~ATTR_mut;
				if (pure == NULL) {
					// only pure generators can be evaluated at compile time
					def->kind |= ATTR_mut;
				}
				def->fields = NULL;

				spread = newAstn(ctx, STMT_ret);
				spread->type = ctx->type_vid;
				spread->ret.func = def;
				spread->ret.value = def->init;
				spread->file = par->file;
				spread->line = par->line;
			}
		}
		else if (!peekToken(ctx, RIGHT_crl)) {
			// zero or copy base: {...0, overrides} or {...instance, overrides}
			spread = expression(ctx, 1);
			if (spread == NULL) {
				error(ctx->rt, ctx->file, ctx->line, ERR_INVALID_INITIALIZER, ast);
			}
		}

		if (skipToken(ctx, RIGHT_crl, 0)) {
			if (spread != NULL && spread->kind == OPER_sel) {
				// undefined initializer: {...?}
				return ctx->init_und;
			}
			if (spread == NULL) {
				error(ctx->rt, variable->file, variable->line, ERR_UNDEFINED_INITIALIZER);
				return ctx->init_und;
			}
			// base with no overrides: {...0}, {...instance}, {...{element}}
			astn result = newAstn(ctx, STMT_beg);
			result->stmt.init = spread;
			result->type = type;
			return result;
		}
		skipToken(ctx, OPER_com, 1);
	}

	if (ast != NULL && !isTypeExpr(ast)) {
		// avoid value initializers: Rect x = roi {};
		error(ctx->rt, ast->file, ast->line, ERR_INVALID_BASE_TYPE, ast);
	}

	astn head = NULL, tail = NULL;
	while ((ast = peekToken(ctx, TOKEN_any)) != NULL) {
		switch (ast->kind) {
			default:
				break;

			case RIGHT_crl:	// '}'
				ast = NULL;
				break;

			case STATIC_kwd:
				// allow static declarations in initializer
				declaration(ctx, qualifier(ctx), NULL, NULL);
				skipToken(ctx, STMT_end, 1);
				continue;
		}
		if (ast == NULL) {
			break;
		}

		// try to read: `<property> ':' <initializer>`
		ast = nextToken(ctx, TOKEN_var, 0);
		if (ast == NULL) {
			// constant indexed override for arrays: `2: value`
			ast = nextToken(ctx, TOKEN_val, 0);
		}
		astn op = nextToken(ctx, OPER_cln, 0);
		if (ast != NULL && op != NULL) {
			astn init = initializer(ctx, NULL);
			op->kind = INIT_set;
			op->op.lhso = ast;
			op->op.rhso = init;
			ast = op;
		}
		else {
			if (ast != NULL) {
				backToken(ctx, ast);
			}
			ast = initializer(ctx, NULL);
		}

		if (ast == NULL) {
			// TODO: error
			break;
		}

		if (tail != NULL) {
			tail->next = ast;
		}
		else {
			head = ast;
		}
		tail = ast;

		// values are separated by comma, a trailing comma is allowed
		if (!skipToken(ctx, OPER_com, 0)) {
			astn semi = nextToken(ctx, STMT_end, 0);
			if (semi != NULL) {
				// enforced: values are separated by comma, statements by semicolon
				error(ctx->rt, semi->file, semi->line, "use comma as value separator in initializers");
				continue;
			}
			astn next = peekToken(ctx, TOKEN_any);
			if (next != NULL && next->kind != RIGHT_crl) {
				error(ctx->rt, next->file, next->line, ERR_UNMATCHED_SEPARATOR, next, OPER_com);
			}
			break;
		}
	}

	skipToken(ctx, RIGHT_crl, 1);
	ast = newAstn(ctx, STMT_beg);
	ast->stmt.stmt = head;
	ast->stmt.init = spread;
	ast->type = type;
	return ast;
}

/** Parse the parameters of a function declaration.
 * @param ctx Compiler context.
 * @param returns The return type of the function.
 * @param function Tag node of the function for position information.
 * @return Expression tree.
 */
static astn parameters(ccContext ctx, symn returns, astn function) {
	astn tok = NULL;

	if (returns != NULL) {
		symn res = install(ctx, tag_name_result, KIND_var | ATTR_mut | refCast(returns), 0, returns, returns->init);
		if (res == NULL) {
			return NULL;
		}

		tok = lnkNode(ctx, res);
		if (function != NULL) {
			res->unit = ctx->unit;
			res->file = function->file;
			res->line = function->line;
		}
	}

	if (peekToken(ctx, RIGHT_par) != NULL) {
		return tok;
	}

	// while there are tokens to read
	while (peekToken(ctx, TOKEN_any) != NULL) {
		ccKind attr = qualifier(ctx);
		astn arg = declaration(ctx, attr, NULL, NULL);

		if (arg == NULL) {
			// probably parse error
			break;
		}

		symn parameter = arg->id.link;

		if (attr & ATTR_stat) {
			fatal(ERR_UNIMPLEMENTED_FEATURE": compile time parameter");
		}

		// fixed size arrays are passed by reference
		if (castOf(parameter->type) == CAST_arr) {
			if (refCast(parameter) == CAST_val) {
				parameter->size = vm_ref_size;
				parameter->kind &= ~MASK_cast;
				parameter->kind |= CAST_ptr;
			}
		}

		tok = argNode(ctx, tok, arg);
		if (attr != 0) {
			error(ctx->rt, arg->file, arg->line, ERR_UNEXPECTED_ATTR, attr);
		}
		if (!skipToken(ctx, OPER_com, 0)) {
			if (skipToken(ctx, PNCT_dot3, 0)) {
				symn arr = newSymn(ctx, KIND_typ);

				// dynamic-size array: int a[]
				addLength(ctx, arr, NULL);
				arr->size = 2 * vm_ref_size;

				// int fun(int a, int b, int refs&...)
				if (isIndirect(parameter) && !isIndirect(parameter->type)) {
					error(ctx->rt, arg->file, arg->line, ERR_INVALID_TYPE, arg);
				}

				arr->kind = ATTR_stat | KIND_typ | CAST_arr;
				arr->offs = vmOffset(ctx->rt, arr);
				arr->type = parameter->type;
				parameter->size = arr->size;
				parameter->type = arr;
				arg->type = arr;

				parameter->kind &= ~MASK_cast;
				parameter->kind |= CAST_arr;
				parameter->kind |= ARGS_varg;
			}
			break;
		}
	}
	return tok;
}

/** Parse variable or function declaration.
 * @param ctx Compiler context.
 * @param attr Extra attributes, like `static`.
 * @param args Out parameter for function arguments.
 * @param doc Documentation string.
 * @return Parsed syntax tree.
 */
static astn declaration(ccContext ctx, ccKind attr, astn *args, const char* doc) {
	// variables declared by statements are mutable by default, parameters are not
	int isStatement = (attr & ATTR_mut) != 0;
	// read typename
	astn tok = expression(ctx, 0);
	if (tok == NULL) {
		error(ctx->rt, ctx->file, ctx->line, ERR_INVALID_TYPE, tok);
		return NULL;
	}

	// check if the expression is a typename
	if (!typeCheck(ctx, NULL, tok, 1)) {
		error(ctx->rt, tok->file, tok->line, ERR_INVALID_TYPE, tok);
		return NULL;
	}
	symn type = linkOf(tok, 1);
	if (type == NULL) {
		error(ctx->rt, tok->file, tok->line, ERR_INVALID_TYPE, tok);
		return NULL;
	}

	astn tag = nextToken(ctx, TOKEN_var, 1);
	if (tag == NULL) {
		tag = tagNode(ctx, tag_name_temp);
		tag->file = tok->file;
		tag->line = tok->line;
	}

	int indirect = skipToken(ctx, OPER_not, 0); // immutable reference: int a!;
	int mutable = skipToken(ctx, OPER_and, 0); // mutable reference: int a&;
	int optional = skipToken(ctx, OPER_sel, 0); // optional reference: int a?;
	int override = skipToken(ctx, OPER_xor, 0); // function override: int a^(int b);

	if ((indirect && mutable) || (indirect && optional)) {
		error(ctx->rt, tag->file, tag->line, ERR_INDIRECTION_MIXING, tag);
	}

	// parse function parameters
	int pure = 0;
	symn params = NULL;
	if (skipToken(ctx, OPER_fnc, 0)) {			// int a(...)
		enter(ctx, tag, NULL);
		astn argRoot = parameters(ctx, type, tag);
		skipToken(ctx, RIGHT_par, 1);

		params = leave(ctx, KIND_fun, vm_stk_align, 0, NULL, NULL);
		type = ctx->type_fun;

		if (args != NULL) {
			*args = argRoot;
		}

		if (mutable) {
			// methods can only be optional, and only for implicit casts: int int?(byte x) { ... }
			todo(ctx->rt, tag->file, tag->line, "invalid mixing of reference types declaring function: %t", tag);
		}

		// pure function: int a!(...), can be evaluated at compile time
		pure = indirect;

		// parse function body
		if (peekToken(ctx, STMT_beg)) {
			int isMember = (attr & ATTR_stat) == 0;
			symn def = declare(ctx, KIND_fun | attr, tag, type, params, doc);
			if (override && def->override == NULL) {
				error(ctx->rt, tag->file, tag->line, ERR_INVALID_OVERRIDE, def);
			}
			if (!override && def->override != NULL) {
				warn(ctx->rt, tag->file, tag->line, WARN_METHOD_OVERRIDE, def->override);
			}
			if (isMember && def->override == NULL && ctx->owner && isTypename(ctx->owner) && !isStatic(ctx->owner)) {
				debug(ctx->rt, def->file, def->line, "Creating virtual method for: %T", def);
				symn impl = declare(ctx, KIND_fun | attr, tag, type, params, doc);
				def->init = lnkNode(ctx, impl);
				def->kind = KIND_var | CAST_ptr;
				def->size = vm_ref_size;
				def = impl;
			}

			// enable parameter lookup
			def->fields = params;

			enter(ctx, tag, def);
			def->init = statement(ctx, NULL);
			if (def->init == NULL) {
				def->init = newAstn(ctx, STMT_beg);
				def->init->type = ctx->type_vid;
			}
			backToken(ctx, newAstn(ctx, STMT_end));
			leave(ctx, KIND_def, -1, 0, NULL, NULL);

			// mark as static and disable parameter lookup
			def->kind |= ATTR_stat;
			def->kind &= ~ATTR_mut;
			if (!pure) {
				// only immutable (pure) functions can be evaluated at compile time
				def->kind |= ATTR_mut;
			}
			def->fields = NULL;
			return tag;
		}

		// unimplemented functions are immutable function references
		indirect = 1;
		mutable = 0;
	}

	if (override) {
		error(ctx->rt, tag->file, tag->line, ERR_VARIABLE_OVERRIDE, tag);
	}

	// parse array dimensions in C order: `int a[2][3]` is an array of 2 elements of type `int[3]`
	ccKind cast = refCast(type);
	symn dimensions = NULL;	// parsed dimensions in reverse order, chained using the type field
	symn dictKey = NULL;	// type of the keys of a dictionary: `int a[string]`
	int dimensionCount = 0;
	while (skipToken(ctx, OPER_idx, 0)) {		// int a[...][][]...
		symn arr = newSymn(ctx, KIND_typ);
		ccKind arrCast;
		dimensionCount += 1;
		if (peekToken(ctx, RIGHT_sqr) != NULL) {
			// dynamic-size array: `int a[]`
			addLength(ctx, arr, NULL);
			arr->size = 2 * vm_ref_size;
			arrCast = CAST_arr;
		}
		else if (skipToken(ctx, OPER_mul, 0)) {
			// unknown-size array: `int a[*]`
			arr->size = vm_ref_size;
			arrCast = CAST_ptr;
		}
		else {
			// TODO: dynamic allocated array: `int a[n]`
			// fixed-size array: `int a[42]`
			// dictionary: `int a[string]`, `string a[int]`
			int64_t length = -1;
			const char *file = ctx->file;
			int line = ctx->line;
			astn len = expression(ctx, 0);
			if (len != NULL) {
				len->type = typeCheck(ctx, NULL, len, 1);
				line = len->line;
				file = len->file;
				symn keyType = len->type != NULL && isTypeExpr(len) ? linkOf(len, 1) : NULL;
				if (keyType != NULL && isTypename(keyType)) {
					// the type of the dictionary is created when the type of the values is known
					if (!isDictKeyType(keyType)) {
						error(ctx->rt, file, line, ERR_INVALID_DICT_KEY_TYPE, len);
					}
					dictKey = keyType;
					skipToken(ctx, RIGHT_sqr, 1);
					continue;
				}
				if (len->type != NULL && eval(ctx, len, len)) {
					length = intValue(len);
				}
			}
			if (length <= 0) {
				error(ctx->rt, file, line, ERR_INVALID_ARRAY_LENGTH, len);
				if (len == NULL || len->type == NULL) {
					// the length can not be type checked: `int a[undefined]`
					len = intNode(ctx, 1);
					length = 1;
				}
			}
			addLength(ctx, arr, len);
			// the size is known only after the element type is linked
			arr->size = length;
			arrCast = CAST_val;
		}
		skipToken(ctx, RIGHT_sqr, 1);

		if (dimensions == NULL) {
			// the first dimension is the outermost
			cast = arrCast;
		}

		arr->kind = ATTR_stat | KIND_typ | CAST_arr;
		arr->offs = vmOffset(ctx->rt, arr);
		arr->type = dimensions;
		dimensions = arr;
	}

	// link the dimensions starting with the innermost: `int a[2][3]` => `(int[3])[2]`
	while (dimensions != NULL) {
		symn arr = dimensions;
		dimensions = arr->type;
		if (isFixedSizeArray(arr)) {
			arr->size *= type->size;
		}
		arr->type = type;
		type = arr;
	}

	if (dictKey != NULL) {
		// dictionary: a record with the references to the values and the keys
		if (dimensionCount > 1) {
			error(ctx->rt, tag->file, tag->line, ERR_INVALID_DICT_DIMENSION, tag);
		}
		type = newDictType(ctx, type, dictKey);
		cast = refCast(type);
	}

	if (isArrayType(type)) {
		if (optional) {
			// optional arrays not supported: are the elements optional, or the array is optional?
			todo(ctx->rt, tag->file, tag->line, "invalid mixing of reference types declaring function: %t", tag);
		}
		attr |= ATTR_opt;
	}

	int copyable = !isIndirect(type) && !isArrayType(type);
	if (indirect || optional || mutable) {
		// immutable reference: int a!;
		attr &= ATTR_stat | ~MASK_attr;

		if (optional) {
			// optional reference: int a?;
			attr |= ATTR_opt;
		}

		if (mutable) {
			// mutable reference: int a&;
			attr |= ATTR_mut;
		}

		if (copyable && (attr & ATTR_stat) == 0) {
			// if reference is static, it will be just a constant: static int a! = 6;
			cast = CAST_ptr;
		}
	} else {
		if (isOptional(type)) {
			attr |= ATTR_opt;
		}

		if (copyable || isMutable(type)) {
			// make copyable arguments mutable
			attr |= ATTR_mut;
		}
	}

	symn def = declare(ctx, (attr & MASK_attr) | KIND_var | cast, tag, type, params, doc);
	if (def != NULL && args != NULL && !pure) {
		// prototype of a native function that is not pure, see: ccAddCall
		def->kind |= ATTR_mut;
	}
	if (def != NULL && params == NULL && enumSignature(type) != NULL) {
		// values of a function enumeration are invokable: `Easing ease = Easing.quad; ease(t);`
		def->params = enumSignature(type);
	}
	if (skipToken(ctx, ASGN_set, 0)) {
		// everything declared inside the initializer is owned by the variable (generators, their static variables),
		// so they are generated and initialized before the variable, the same way as the static members of a function
		enter(ctx, tag, def);
		astn init = initializer(ctx, def);
		symn inner = leave(ctx, KIND_def, 0, 0, NULL, NULL);
		if (def != NULL && !isStatic(def) && ctx->owner != NULL && isFunction(ctx->owner)) {
			// local variable, even if declared in a nested block: owned by the function
			for (symn sym = inner; sym != NULL; sym = sym->next) {
				sym->owner = ctx->owner;
			}
		}
		if (init == NULL || init == ctx->init_und) {
			// undefined initializer: {...?}
			def->init = init;
			return tag;
		}

		if (init->kind == TOKEN_val && init->type == ctx->type_str
				&& isFixedSizeArray(type) && type->type == ctx->type_chr) {
			// syntactic sugar: char buf[64] = "str" => {...0, 0: 's', 1: 't', 2: 'r'}
			const char *str = init->id.name;
			size_t strLen = strlen(str);
			symn len = type->fields;
			int64_t count = len != NULL && len->init != NULL ? intValue(len->init) : 0;
			if ((int64_t) strLen >= count) {
				error(ctx->rt, init->file, init->line, "string does not fit into the array (needs a zero terminator): %t", init);
			}
			else {
				astn block = newAstn(ctx, STMT_beg);
				astn zero = intNode(ctx, 0);
				zero->file = init->file;
				zero->line = init->line;
				block->stmt.init = zero;
				block->file = init->file;
				block->line = init->line;
				astn tail = NULL;
				for (size_t i = 0; i < strLen; i += 1) {
					astn key = intNode(ctx, (int64_t) i);
					astn chr = intNode(ctx, str[i]);
					chr->type = ctx->type_chr;
					astn item = opNode(ctx, NULL, INIT_set, key, chr);
					item->file = key->file = chr->file = init->file;
					item->line = key->line = chr->line = init->line;
					if (tail != NULL) {
						tail->next = item;
					} else {
						block->stmt.stmt = item;
					}
					tail = item;
				}
				init = block;
			}
		}

		if (init->kind == STMT_beg) {
			if (def->owner != NULL && def->owner == ctx->owner && isTypename(def->owner) && !isStatic(def) && (!isArrayType(type) || isFixedSizeArray(type))) {
				// default initializer of a record member: `Inner member = {...};`
				// the literal can not be expanded on the member, there is no instance to initialize,
				// so create a static variable with the value, then use it to initialize the member (same as for methods).
				// fixed size arrays are values: `int member[3] = {1, 2, 3};`
				int isArray = isFixedSizeArray(type);
				ccKind kind = (def->kind & MASK_attr) | ATTR_stat | KIND_var | (isArray ? CAST_val : refCast(type));
				symn value = install(ctx, tag_name_temp, kind, isArray ? type->size : 0, type, NULL);
				astn valueTag = lnkNode(ctx, value);
				valueTag->file = tag->file;
				valueTag->line = tag->line;
				value->unit = ctx->unit;
				value->file = tag->file;
				value->line = tag->line;
				value->tag = valueTag;
				// the static variable is initialized using the declarations of the initializer
				for (symn sym = inner; sym != NULL; sym = sym->next) {
					sym->owner = value;
				}
				value->init = expandInitializer(ctx, value, init);
				if (value->init != NULL) {
					value->init->type = type;
				}

				init = lnkNode(ctx, value);
				init->file = tag->file;
				init->line = tag->line;
			} else {
				if (isStatement && copyable && !optional && castOf(def) == CAST_ptr && !isStatic(def)) {
					// reference initialized with a literal: `Inner value! = {...};`
					// there is no instance to reference, so the variable becomes the value itself,
					// same as for static references: `static Inner value! = {...};`
					def->kind = (def->kind & ~MASK_cast) | refCast(type);
					def->size = type->size;
				}
				init = expandInitializer(ctx, def, init);
				if (init != NULL) {
					init->type = type;
				}
			}
		}
		else if (init->type != ctx->emit_opc) {
			if (isOptional(def) && !isArrayType(def->type)) {
				// optional target receives null if the name is not found: `Enum value? = Enum[name];`
				// arrays are always optional, but their elements are copied: `string value = dictionary[key];`
				optionalLookup(ctx, init);
			}
			if (!canAssign(ctx, def, init, ATTR_mut | ATTR_opt)) {
				if (!canAssign(ctx, def, init, 0)) {
					error(ctx->rt, init->file, init->line, ERR_INVALID_INITIALIZER, init);
				}
				else if (!canAssign(ctx, def, init, ATTR_mut)) {
					// mutable reference to an immutable value: `int a& = immutable_int;`
					error(ctx->rt, init->file, init->line, ERR_INVALID_MUTABLE_REF, init);
				}
				else {
					// optional value assigned to a non-optional reference: `int a& = null;`
					raise(ctx->rt, ctx->errOptionalAssign ? raiseError : raiseWInit, init->file, init->line, ERR_INVALID_INITIALIZER, init);
				}
			}
		}
		if (canAssign(ctx, def, init, 0) && !canAssign(ctx, def, init, ATTR_stat)) {
			// float64 x& = pointer;
			raise(ctx->rt, raiseWInit, init->file, init->line, WARN_UNTYPED_POINTER, init, def);
		}
		def->init = init;
	}

	return tag;
}

/** Parse the declaration of an alias/inline expression.
 * @param ctx Compiler context.
 * @param attr Extra attributes, like `static`.
 * @param doc Documentation node.
 * @return Root of declaration.
 */
static astn declare_alias(ccContext ctx, ccKind attr, astn doc) {
	symn type = NULL;
	astn tag;

	if (!skipToken(ctx, INLINE_kwd, 1)) {
		dbgTraceAst(peekToken(ctx, TOKEN_any));
		return NULL;
	}

	// inline "file.cmpl"
	if ((tag = nextToken(ctx, TOKEN_val, 0))) {
		ccToken optional = skipToken(ctx, OPER_sel, 0);
		skipToken(ctx, STMT_end, 1);

		if (!ctx->inStaticIfFalse && ccInline(ctx, tag) != 0) {
			if (optional) {
				warn(ctx->rt, tag->file, tag->line, ERR_OPENING_FILE, tag->id.name);
			} else {
				error(ctx->rt, tag->file, tag->line, ERR_OPENING_FILE, tag->id.name);
			}
		}
		// `inline "file.cmpl"` declares no symbol of its own; preserve any
		// pending doc-comment as a placeholder so it survives into the dump
		// instead of silently tripping ERR_INVALID_DOC_COMMENT.
		return declareDocSymbol(ctx, doc, tag, doc_tag_inline);
	}

	int isOptional = 0;
	tag = nextToken(ctx, TOKEN_any, 1);
	if (tag == NULL) {
		return NULL;
	}

	ccToken operator = tag->kind;
	if (tag->kind == TOKEN_var) {
		isOptional = skipToken(ctx, OPER_sel, 0);
		operator = TOKEN_any;
	} else {
		const char *op = token_tbl[tag->kind].op;
		if (op == NULL) {
			error(ctx->rt, tag->file, tag->line, ERR_UNEXPECTED_TOKEN, tag);
			skipToken(ctx, STMT_end, 1);
			return NULL;
		}
		size_t len = strlen(op);
		tag->kind = TOKEN_var;
		tag->id.link = NULL;
		tag->id.hash = rehash(op, len);
		tag->id.name = ccUniqueStr(ctx, op, len, tag->id.hash);
		if (doc == NULL) {
			doc = tag;
		}
	}

	enter(ctx, tag, NULL);

	if (skipToken(ctx, OPER_fnc, 0)) {
		parameters(ctx, ctx->type_vid, tag);
		skipToken(ctx, RIGHT_par, 1);
	}

	skipToken(ctx, ASGN_set, 1);
	astn init = initializer(ctx, NULL);
	symn params = leave(ctx, KIND_fun, vm_stk_align, 0, NULL, NULL);
	if (init == NULL) {
		dbgTraceAst(init);
		return NULL;
	}
	if (operator != TOKEN_any) {
		int args = -1; // exclude result
		for (symn p = params; p != NULL; p = p->next) {
			args += 1;
		}
		switch (operator) {
			// both binary and unary operators
			case OPER_pls:
			case OPER_add:
			case OPER_mns:
			case OPER_sub:
				if (args != 1 && args != 2) {
					error(ctx->rt, tag->file, tag->line, ERR_INVALID_OPERATOR_ARG, operator, args);
				}
				break;

			default:
				if (args != token_tbl[operator].args) {
					error(ctx->rt, tag->file, tag->line, ERR_INVALID_OPERATOR_ARGC, operator, token_tbl[operator].args, args);
				}
				break;
		}
	}
	symn tagTyp = tagType(ctx, tag);
	if (init->kind == STMT_beg) {
		type = tagTyp;
		if (type != NULL && params != NULL) {
			// force result to be a variable
			params->type = type;
			params->size = type->size;
			params->init = type->init;
			params->kind = ARGS_inln | KIND_var;
		}
		init = expandInitializer(ctx, params, init);
		for (astn n = init->stmt.stmt; n != NULL; n = n->next) {
			if (!typeCheck(ctx, NULL, n, 0)) {
				error(ctx->rt, n->file, n->line, ERR_INVALID_TYPE, n);
			}
			n->type = ctx->type_vid;
		}
		fatal("%?s:%?u: "ERR_UNIMPLEMENTED_FEATURE": %-t", tag->file, tag->line, init);
	} else {
		type = typeCheck(ctx, NULL, init, 1);
		if (tagTyp != NULL && isTypename(tagTyp) && type == ctx->emit_opc) {
			// inline int32(uint32 x) = emit(x);
			if (isOptional) {
				attr |= ATTR_opt;
				isOptional = 0;
			}
			type = tagTyp;
		}
		/* TODO: evaluate inline expressions
		struct astNode value;
		if (eval(cc, &value, init)) {
			init = dupNode(cc, &value);
		}*/
	}
	init->type = type;
	if (type == NULL || isOptional) {
		// raise the error if lookup failed
		error(ctx->rt, init->file, init->line, ERR_INVALID_TYPE, init);
	}
	if (params != NULL) {
		size_t offs = 0;
		if (type != NULL) {
			// update the result variable, make it inline
			params->type = type;
			params->size = refSize(type);
			params->init = type->init;
			params->kind = (params->kind & ~MASK_cast) | refCast(type);
		}
		for (symn param = params; param != NULL; param = param->next) {
			int usages = 0;
			for (astn use = param->use; use != NULL; use = use->id.used) {
				if (use != param->tag) {
					usages += 1;
				}
			}

			if (!(param->kind & ARGS_inln) && (isInline(param) || usages < 2)) {
				// mark parameter as inline if it was not used more than once
				param->kind = (param->kind & ~MASK_kind) | KIND_def;
			}
			else {
				// mark params used more than once to be cached
				offs += padOffset(param->size, vm_stk_align);
				param->offs = offs;
			}
		}
		type = ctx->type_fun;
	}
	else {
		type = ctx->type_rec;
		// allow: `inline sin = double.sin;`
		symn initLnk = linkOf(init, 0);
		if (initLnk && initLnk->params) {
			params = initLnk->params;
		}
	}
	skipToken(ctx, STMT_end, 1);

	symn def = declare(ctx, (attr & MASK_attr) | KIND_def | ATTR_stat, tag, type, params, docText(doc));
	if (def != NULL) {
		def->params = params;
		def->init = init;
		def->size = 0;
	}

	return tag;
}

/** Parse the declaration of a record (struct).
 * @param ctx Compiler context.
 * @param attr Extra attributes, like `static`.
 * @param doc Documentation string.
 * @return Root of declaration.
 */
static astn declare_record(ccContext ctx, ccKind attr, const char* doc) {
	if (!skipToken(ctx, RECORD_kwd, 1)) {
		dbgTraceAst(peekToken(ctx, 0));
		return NULL;
	}

	astn tag = nextToken(ctx, TOKEN_var, 0);
	int expose = 0;
	if (tag == NULL) {
		tag = tagNode(ctx, unknown_tag);
		expose = 1;
	}

	size_t baseSize = 0;
	size_t align = vm_mem_align;
	ccKind cast = CAST_val;
	symn extends = NULL;
	symn partial = NULL;

	if (attr & ATTR_stat) {
		// make not instantiable
		if (typeCheck(ctx, NULL, tag, 0) != NULL && isTypename(tag->id.link)) {
			partial = tag->id.link;
			baseSize = partial->size;
		}
		cast = CAST_vid;
	}

	if (skipToken(ctx, OPER_cln, 0)) {			// ':' base type or packing
		astn tok = expression(ctx, 0);
		if (tok == NULL) {
			error(ctx->rt, tag->file, tag->line, ERR_INVALID_BASE_OR_PACK, peekToken(ctx, TOKEN_any));
		}
		else if (!typeCheck(ctx, NULL, tok, 1)) {
			error(ctx->rt, tok->file, tok->line, ERR_INVALID_BASE_OR_PACK, tok);
		}
		else {
			// type-check the base type or packing
			if (isTypeExpr(tok)) {
				// ':' extended type
				extends = linkOf(tok, 1);
				baseSize = extends->size;
				align = vm_ref_size;
				if (extends != NULL && isObjectType(extends)) {
					cast = CAST_obj;
				}
				else if (partial != NULL && extends == partial) {
					// partial type extending itself: `static struct Float64: Float64 { ... }`
					warn(ctx->rt, tok->file, tok->line, ERR_STATIC_INHERITANCE, tok);
				}
				else {
					// : nonsense
					error(ctx->rt, tok->file, tok->line, ERR_INVALID_INHERITANCE, tok);
				}
			} else {
				// ':' packed type
				struct astNode tmp = {0};
				if (eval(ctx, &tmp, tok) != CAST_i64) {
					error(ctx->rt, tok->file, tok->line, ERR_INVALID_BASE_OR_PACK, tok, "must be an integer constant");
				}
				else if (tmp.cInt < 0 || tmp.cInt > 32) {
					// alignment must be a small number: 0 ... 32
					error(ctx->rt, tok->file, tok->line, ERR_INVALID_BASE_OR_PACK, tok, "must be a small number");
				}
				else if ((tmp.cInt & (tmp.cInt - 1)) != 0) {
					// alignment must be a power of 2: 0, 1, 2, 4, 8, ...
					error(ctx->rt, tok->file, tok->line, ERR_INVALID_BASE_OR_PACK, tok, "must be a power of 2");
				}
				else if ((attr & ATTR_stat) != 0) {
					// static struct can not be re-aligned
					error(ctx->rt, tok->file, tok->line, ERR_INVALID_BASE_TYPE, tok, "can not realign");
				}
				else {
					align = tmp.cInt;
				}
			}
		}
	}

	skipToken(ctx, STMT_beg, 1);	// '{'

	dieif(partial != NULL && cast != CAST_vid, ERR_INTERNAL_ERROR);
	dieif(partial == NULL && extends != NULL && cast != CAST_obj, ERR_INTERNAL_ERROR);

	symn type = partial != NULL ? partial : extends != NULL ? extends : ctx->type_rec;
	if (partial != NULL && partial->nest == ctx->nest) {
		// todo: type = partial; // update previously defined type with new fields
		type = declare(ctx, KIND_typ | attr | cast, tag, type, NULL, doc);
		dbgInfo("update previously defined type with new fields");
	} else {
		type = declare(ctx, KIND_typ | attr | cast, tag, type, NULL, doc);
	}

	symn fields = extends ? extends->fields : type->fields;
	type->fields = fields; // allow lookup of fields from base type
	type->size = baseSize;

	enter(ctx, tag, type);
	statement_list(ctx);
	type->fields = leave(ctx, KIND_typ | attr, align, baseSize, &type->size, fields);
	type->kind |= ATTR_stat;
	if (expose) {
		// HACK: convert the type into a variable of its own type ...?
		type->kind = KIND_var | CAST_val;
		type->type = type;

		for (symn field = type->fields; field != fields; field = field->next) {
			symn link = install(ctx, field->name, KIND_def, 0, field->type, field->tag);
			link->unit = field->unit;
			link->file = field->file;
			link->line = field->line;
			link->doc = field->doc;
		}
	}

	skipToken(ctx, RIGHT_crl, 1);	// '}'
	return tag;
}

/// Declare the static table of the values of an enumeration: `element .values[length]`.
static symn declareEnumTable(ccContext ctx, astn at, const char *name, symn element, int64_t length) {
	symn array = newSymn(ctx, KIND_typ);
	addLength(ctx, array, intNode(ctx, length));
	array->kind = ATTR_stat | KIND_typ | CAST_arr;
	array->offs = vmOffset(ctx->rt, array);
	array->size = length * element->size;
	array->type = element;

	astn tag = tagNode(ctx, name);
	tag->file = at->file;
	tag->line = at->line;
	return declare(ctx, ATTR_stat | KIND_var | CAST_val, tag, array, NULL, NULL);
}

/// Initialize a static table of an enumeration with the collected values.
static void initEnumTable(ccContext ctx, symn table, astn init) {
	init->lst.tail = NULL;
	table->init = expandInitializer(ctx, table, init);
	if (table->init != NULL) {
		table->init->type = table->type;
	}
}

/// Append the next value to the initializer list of the values table.
static void addEnumValue(astn list, astn value, astn tag) {
	if (value->file == NULL) {
		value->file = tag->file;
		value->line = tag->line;
	}
	value->next = NULL;
	addTail(list, value);
}

/** Parse the function base type of an enumeration: `float64(float64 t)`.
 * The base type is an anonymous function type, holding the signature of the values in its parameters.
 * @param ctx Compiler context.
 * @param tok The return type of the function.
 * @return The function type, or null on error.
 */
static symn enumFunction(ccContext ctx, astn tok) {
	if (!typeCheck(ctx, NULL, tok, 1) || !isTypeExpr(tok)) {
		error(ctx->rt, tok->file, tok->line, ERR_INVALID_BASE_TYPE, tok);
		return NULL;
	}
	symn returns = linkOf(tok, 1);
	skipToken(ctx, OPER_fnc, 1);
	enter(ctx, tok, NULL);
	parameters(ctx, returns, tok);
	skipToken(ctx, RIGHT_par, 1);
	symn params = leave(ctx, KIND_fun, vm_stk_align, 0, NULL, NULL);

	symn function = newSymn(ctx, KIND_typ);
	function->kind = ATTR_stat | KIND_typ | CAST_ptr;
	function->offs = vmOffset(ctx->rt, function);
	function->name = ctx->type_fun->name;
	function->size = ctx->type_fun->size;
	function->type = ctx->type_rec;
	function->params = params;
	return function;
}

/** Parse the declaration of an enumeration.
 * The values of a named enumeration are also stored in a static table, in the order of declaration:
 * `Enum[i]` is the i-th value, `Enum.length` is the count of the values.
 * The members of an enumeration with a record base type are references to the elements of the table.
 * @param ctx Compiler context.
 * @param doc Documentation string.
 * @return root of declaration.
 */
static astn declare_enum(ccContext ctx, const char* doc) {
	if (!skipToken(ctx, ENUM_kwd, 1)) {
		dbgTraceAst(peekToken(ctx, 0));
		return NULL;
	}

	astn tag = nextToken(ctx, TOKEN_var, 0);
	symn base = ctx->type_int;
	int untyped = tag == NULL;

	if (skipToken(ctx, OPER_cln, 0)) {			// ':' base type
		astn next = ctx->nextToken;
		untyped = 0;
		if (next != NULL && next->kind == TOKEN_var && next->next != NULL && next->next->kind == OPER_fnc) {
			// function base type: `enum Easing: float64(float64 t) { ... }`
			base = enumFunction(ctx, nextToken(ctx, TOKEN_var, 0));
		}
		else if ((next = expression(ctx, 0)) != NULL) {
			base = NULL;
			// type-check the base type
			if (typeCheck(ctx, NULL, next, 0) && isTypeExpr(next)) {
				base = linkOf(next, 1);
			}
			else {
				error(ctx->rt, next->file, next->line, ERR_INVALID_BASE_TYPE, next);
			}
		}
		else {
			error(ctx->rt, ctx->file, ctx->line, ERR_INVALID_BASE_TYPE, peekToken(ctx, TOKEN_any));
		}
	}
	if (base == NULL) {
		base = ctx->type_int;
	}

	symn type = NULL;
	if (tag != NULL) {
		type = declare(ctx, ATTR_stat | KIND_typ | CAST_enm, tag, base, NULL, doc);
		enter(ctx, tag, type);
	}

	// members of a record or object enumeration are the elements of the table of values
	int isRecord = refCast(base) == CAST_val || isObjectType(base);
	// members of a function enumeration are references to functions, invokable with the signature of the base type
	symn signature = base->params;
	astn ast = initializer(ctx, NULL);
	if (ast == NULL || ast->kind != STMT_beg) {
		error(ctx->rt, ctx->file, ctx->line, ERR_INITIALIZER_EXPECTED, ast);
		ast = NULL;
	}

	int64_t length = 0;
	for (astn prop = ast ? ast->stmt.stmt : NULL; prop != NULL; prop = prop->next) {
		length += 1;
	}

	symn values = NULL;
	astn valuesInit = NULL;
	if (length > 0 && (type != NULL || isRecord)) {
		// static table of the values: `base .values[length]`
		values = declareEnumTable(ctx, ast, tag_enum_values, base, length);
		valuesInit = newAstn(ctx, STMT_beg);
		valuesInit->file = ast->file;
		valuesInit->line = ast->line;
	}
	else if (isRecord || signature != NULL) {
		error(ctx->rt, ctx->file, ctx->line, ERR_INVALID_BASE_TYPE, tag);
	}

	if (values != NULL && type != NULL) {
		astn countInit = castTo(ctx, intNode(ctx, length), ctx->type_int);
		symn count = install(ctx, "length", ATTR_stat | KIND_def | refCast(ctx->type_int), 0, ctx->type_int, countInit);
		if (count != NULL) {
			count->doc = type_doc_builtin;
		}
	}

	int64_t index = 0;
	int64_t nextValue = 0;
	for (astn prop = ast ? ast->stmt.stmt : NULL; prop != NULL; prop = prop->next, index += 1) {
		astn id = prop->kind == INIT_set ? prop->op.lhso : prop;
		if (id == NULL || id->kind != TOKEN_var) {
			error(ctx->rt, prop->file, prop->line, ERR_INITIALIZER_EXPECTED, prop);
			continue;
		}

		// enumeration values are documented public symbols
		symn member = declare(ctx, ATTR_stat | KIND_def | CAST_val, id, base, NULL, id->id.name);

		if (isRecord) {
			if (id == prop) {
				error(ctx->rt, id->file, id->line, ERR_INITIALIZER_EXPECTED, prop);
				continue;
			}
			if (values == NULL) {
				continue;
			}
			// the value is type-checked with the initialization of the table: `.values[index] = value`
			addEnumValue(valuesInit, prop->op.rhso, id);

			// the member is a reference to the element of the table: `Enum.Member => .values[index]`
			astn element = opNode(ctx, base, OPER_idx, lnkNode(ctx, values), intNode(ctx, index));
			element->file = element->op.lhso->file = element->op.rhso->file = id->file;
			element->line = element->op.lhso->line = element->op.rhso->line = id->line;
			member->init = castTo(ctx, element, type);
			if (type != NULL) {
				member->type = type;
			}
			dbgInfo("%s:%u: enum.member: `%t` => %+T", prop->file, prop->line, prop, member);
			continue;
		}

		if (signature != NULL) {
			if (id == prop) {
				error(ctx->rt, id->file, id->line, ERR_INITIALIZER_EXPECTED, prop);
				continue;
			}
			if (values == NULL) {
				continue;
			}
			// the value must be a function matching the signature: `quad: quadFn`
			astn value = prop->op.rhso;
			if (!typeCheck(ctx, NULL, value, 1)) {
				continue;
			}
			struct symNode function = {0};
			function.name = member->name;
			function.kind = KIND_var | CAST_ptr;
			function.type = ctx->type_fun;
			function.params = signature;
			symn linked = linkOf(value, 1);
			if (linked == NULL || !isFunction(linked) || !canAssign(ctx, &function, value, 0)) {
				error(ctx->rt, id->file, id->line, ERR_INVALID_VALUE_ASSIGN, member, value);
				continue;
			}
			member->init = value;
			member->type = type;
			member->params = signature;
			addEnumValue(valuesInit, lnkNode(ctx, member), id);
			dbgInfo("%s:%u: enum.member: `%t` => %+T", prop->file, prop->line, prop, member);
			continue;
		}

		astn value = NULL;
		if (id == prop) {
			value = intNode(ctx, nextValue);
		}
		else {
			struct astNode temp;
			// TODO: type-check value
			value = prop->op.rhso;

			if (!typeCheck(ctx, NULL, value, 1)) {
				continue;
			}
			switch (eval(ctx, &temp, value)) {
				default:
					error(ctx->rt, id->file, id->line, ERR_INVALID_VALUE_ASSIGN, member, value);
					break;

				case CAST_bit:
				case CAST_f32:
				case CAST_f64:
					value = dupNode(ctx, &temp);
					break;

				case CAST_i32:
				case CAST_i64:
				case CAST_u32:
				case CAST_u64:
					nextValue = intValue(&temp);
					value = dupNode(ctx, &temp);
					break;
			}
		}
		nextValue += 1;
		if (untyped && id != prop && value->type != NULL) {
			// anonymous enumeration without base type, the member has the type of its value: `enum { max: 0xffffffffU }`
			member->type = id->type = value->type;
		}
		if (!canAssign(ctx, member, value, 0)) {
			error(ctx->rt, id->file, id->line, ERR_INVALID_VALUE_ASSIGN, member, value);
		}
		member->init = castTo(ctx, value, type == NULL ? member->type : type);
		if (values != NULL) {
			addEnumValue(valuesInit, lnkNode(ctx, member), id);
		}
		dbgInfo("%s:%u: enum.member: `%t` => %+T", prop->file, prop->line, prop, member);
	}

	if (values != NULL) {
		initEnumTable(ctx, values, valuesInit);
	}
	if (values != NULL && type != NULL && ctx->type_string != NULL) {
		// static table of the names, an enumeration is a dictionary: `base values[string] = Enum;`
		symn names = declareEnumTable(ctx, ast, tag_enum_names, ctx->type_string, length);
		astn namesInit = newAstn(ctx, STMT_beg);
		namesInit->file = ast->file;
		namesInit->line = ast->line;
		for (astn prop = ast->stmt.stmt; prop != NULL; prop = prop->next) {
			astn id = prop->kind == INIT_set ? prop->op.lhso : prop;
			if (id == NULL || id->kind != TOKEN_var) {
				continue;
			}
			addEnumValue(namesInit, strNode(ctx, id->id.name), id);
		}
		if (names != NULL) {
			initEnumTable(ctx, names, namesInit);
		}
	}

	if (type != NULL) {
		type->fields = leave(ctx, KIND_typ, vm_stk_align, 0, &type->size, NULL);
		type->size = isRecord ? vm_ref_size : base->size;
	}

	return tag;
}

/** Parse if statement: `if ([init;] test) statement [else statement]`.
 * The init part must be a declaration; if the test part is missing,
 * the declared variable converted to boolean is used as condition.
 * @param ctx Compiler context.
 * @param attr Extra attributes, like `static`.
 * @return The parsed syntax tree.
 */
static astn statement_if(ccContext ctx, ccKind attr) {
	astn ast = nextToken(ctx, STMT_if, 1);
	if (ast == NULL) {
		dbgTraceAst(ast);
		return NULL;
	}

	skipToken(ctx, OPER_fnc, 1);
	astn test = expression(ctx, 0);
	// static if statement true branch does not enter a new scope to expose declarations.
	int staticIf = (attr & ATTR_stat) != 0;
	int enterThen = 1;
	int enterElse = 1;

	if (test != NULL) {
		test->type = typeCheck(ctx, NULL, test, 1);
		if (staticIf) {
			struct astNode value;
			if (eval(ctx, &value, test)) {
				if (bolValue(&value)) {
					enterThen = 0;
				} else {
					enterElse = 0;
				}
				// keep the value of the condition, the code generator will not evaluate it again
				ast->stmt.init = intNode(ctx, bolValue(&value));
				ast->stmt.init->type = ctx->type_bol;
			} else {
				error(ctx->rt, test->file, test->line, ERR_INVALID_CONST_EXPR, test);
			}
			if (enterThen) {
				enter(ctx, ast, NULL);
			}
		} else {
			if (enterThen) {
				enter(ctx, ast, NULL);
			}
			if (pushBackTypeExpr(ctx, test)) {
				astn def = declaration(ctx, ATTR_mut, NULL, NULL);
				if (def != NULL) {
					def->type = typeCheck(ctx, NULL, def, 1);
					ast->stmt.init = def;
				}
				if (skipToken(ctx, STMT_end, 0) && !peekToken(ctx, RIGHT_par)) {
					// if (declaration; condition)
					test = expression(ctx, 0);
					if (test != NULL) {
						test->type = typeCheck(ctx, NULL, test, 1);
					}
				}
				else if (def != NULL && def->id.link->init != NULL) {
					// if (declaration) => if (declaration; bool(variable))
					if (isIndirect(def->id.link)) {
						test = opNode(ctx, NULL, OPER_cne, lnkNode(ctx, def->id.link), tagNode(ctx, "null"));
					} else {
						test = lnkNode(ctx, def->id.link);
					}
					test->type = typeCheck(ctx, NULL, test, 1);
				}
			}
			if (test != NULL && test->type != NULL && test->type != ctx->type_bol) {
				// the condition must be a boolean expression
				test = castTo(ctx, test, ctx->type_bol);
			}
		}
		ast->stmt.test = test;
	}
	skipToken(ctx, RIGHT_par, 1);

	int insideStaticIf = ctx->inStaticIfFalse;
	ctx->inStaticIfFalse = insideStaticIf || (staticIf && enterThen);

	if (peekToken(ctx, ELSE_kwd)) {
		// hack: allow else without statement: if (condition) else {statements}
		backToken(ctx, newAstn(ctx, STMT_end));
	}

	ast->stmt.stmt = statement(ctx, NULL);

	// parse else part if next token is 'else'
	if (skipToken(ctx, ELSE_kwd, 0)) {
		if (enterThen) {
			leave(ctx, KIND_def, 0, 0, NULL, NULL);
			enterThen = 0;
		}
		if (enterElse) {
			enter(ctx, ast, NULL);
			enterThen = 1;
		}
		ctx->inStaticIfFalse = insideStaticIf || (staticIf && enterElse);
		ast->stmt.step = statement(ctx, NULL);
	}

	if (enterThen) {
		leave(ctx, KIND_def, 0, 0, NULL, NULL);
	}
	ctx->inStaticIfFalse = insideStaticIf;

	return ast;
}

/** Parse for statement: `for ([init;] test [; step]) statement`.
 * Allowed forms: `for (init; test; step)`, `for (init; test)` and `for (test)`.
 * @param ctx Compiler context.
 * @return The parsed syntax tree.
 */
static astn statement_for(ccContext ctx) {
	astn ast = nextToken(ctx, STMT_for, 1);
	if (ast == NULL) {
		dbgTraceAst(ast);
		return NULL;
	}

	enter(ctx, ast, NULL);
	skipToken(ctx, OPER_fnc, 1);

	int isDecl = 0;
	astn init = peekToken(ctx, STMT_end) ? NULL : expression(ctx, 0);
	if (init != NULL) {
		init->type = typeCheck(ctx, NULL, init, 1);
		if (pushBackTypeExpr(ctx, init)) {
			init = declaration(ctx, ATTR_mut, NULL, NULL);
			isDecl = 1;
			if (init != NULL && init->id.link->init != NULL) {
				astn astInit = init->id.link->init;
				astInit->type = typeCheck(ctx, NULL, astInit, 1);
			}
		}
	}

	if (peekToken(ctx, OPER_cln)) {
		// transform `for (type value : values) {...}` to
		// `for (type value, iterator .it = iterator(values); .it.next(&value); ) {...}`
		// `for (iterator value = iterator(values); value.next(); ) {...}`
		// depending on the result type of: `iterator(values)`
		fatal(ERR_UNIMPLEMENTED_FEATURE);
	}

	astn test = NULL;
	if (!isDecl && init != NULL && peekToken(ctx, RIGHT_par)) {
		// for (test): the single expression is the loop condition
		test = init;
		init = NULL;
	} else {
		skipToken(ctx, STMT_end, 1);
		test = peekToken(ctx, STMT_end) || peekToken(ctx, RIGHT_par) ? NULL : expression(ctx, 0);
		if (test != NULL) {
			test->type = typeCheck(ctx, NULL, test, 1);
		}
		// for (init; test): the step part is optional
		if (skipToken(ctx, STMT_end, 0)) {
			astn step = peekToken(ctx, RIGHT_par) ? NULL : expression(ctx, 0);
			if (step != NULL) {
				step->type = typeCheck(ctx, NULL, step, 1);
				ast->stmt.step = step;
			}
		}
	}
	ast->stmt.init = init;

	if (test != NULL && test->type != NULL && test->type != ctx->type_bol) {
		// the condition must be a boolean expression
		test = castTo(ctx, test, ctx->type_bol);
	}
	ast->stmt.test = test;

	skipToken(ctx, RIGHT_par, 1);

	enter(ctx, ast, NULL);
	ast->stmt.stmt = statement(ctx, NULL);
	leave(ctx, KIND_def, 0, 0, NULL, NULL);
	leave(ctx, KIND_def, 0, 0, NULL, NULL);

	ast->type = ctx->type_vid;
	return ast;
}

/** Parse all the statements in the current scope.
 * @param ctx Compiler context.
 * @return The parsed statements chained by ->next, NULL if no statements parsed.
 */
static astn statement_list(ccContext ctx) {
	astn head = NULL, tail = NULL;
	astn ast, doc = NULL;
	while ((ast = ctx->nextToken) != NULL) {
		if (ast->kind == TOKEN_doc) {
			ctx->nextToken = ctx->nextToken->next;
			declareDocSymbol(ctx, doc, NULL, doc_tag_statement);
			doc = ast;
			continue;
		}

		if (ast->kind == RIGHT_crl) {
			// end of statement list
			break;
		}

		int leaveScope = 0;
		if (ast->kind == STMT_beg) {
			enter(ctx, ast, NULL);
			leaveScope = 1;
		}
		if ((ast = statement(ctx, doc))) {
			if (tail != NULL) {
				tail->next = ast;
			} else {
				head = ast;
			}
			tail = ast;
		}
		if (leaveScope) {
			leave(ctx, KIND_def, 0, 0, NULL, NULL);
		}
		doc = NULL;
	}

	// process trailing doc comments
	declareDocSymbol(ctx, doc, NULL, doc_tag_statement);
	return head;
}

/**
 * Parse statement.
 *
 * @param ctx Compiler context.
 * @param docNode Documentation tree node.
 * @return parsed syntax tree.
 */
static astn statement(ccContext ctx, astn docNode) {
	const char *doc = docText(docNode);
	const char *file = ctx->file;
	int line = ctx->line;
	int validStart = 1;
	astn check = NULL;
	astn ast = NULL;
	int staticCall = 0;

	//~ skip to the first valid statement start
	while ((ast = peekToken(ctx, TOKEN_any)) != NULL) {
		switch (ast->kind) {
			default:
				// valid statement start
				file = ast->file;
				line = ast->line;
				ast = NULL;
				break;

			// invalid statement start tokens
			case RIGHT_par:
			case RIGHT_sqr:
			case RIGHT_crl:
			case TOKEN_any:
				if (validStart == 1) {
					error(ctx->rt, ast->file, ast->line, ERR_UNEXPECTED_TOKEN, ast);
					validStart = 0;
				}
				skipToken(ctx, TOKEN_any, 0);
				break;
		}
		if (ast == NULL) {
			break;
		}
	}

	// parse the statement
	ccKind attr = qualifier(ctx);
	ast = nextToken(ctx, TOKEN_any, 0);
	if (ast == NULL) {
		warn(ctx->rt, file, line, WARN_NO_NEW_LINE_AT_END, ast);
		return NULL;
	}

	switch (ast->kind) {
		case STMT_end:             // ;
			warn(ctx->rt, ast->file, ast->line, WARN_EMPTY_STATEMENT, ast);
			recycle(ctx, ast);
			ast = NULL;
			break;

		case STMT_beg:   // { ... }
			ast->stmt.stmt = statement_list(ctx);
			skipToken(ctx, RIGHT_crl, 1);
			ast->type = ctx->type_vid;

			if (ast->stmt.stmt == NULL) {
				// remove nodes such: {{;{;};{}{}}}
				recycle(ctx, ast);
				ast = NULL;
			}
			break;

		case STMT_if:   // if (...)
			backToken(ctx, ast);
			ast = statement_if(ctx, attr);
			if (ast != NULL) {
				ast->type = ctx->type_vid;
				astn ifThen = ast->stmt.stmt;
				// force static if to use compound statements
				if (ifThen != NULL && ifThen->kind != STMT_beg) {
					ast->stmt.stmt = expand2Statement(ctx, ifThen, 1);
					if (attr & ATTR_stat) {
						error(ctx->rt, ifThen->file, ifThen->line, WARN_USE_BLOCK_STATEMENT, ifThen);
					} else {
						warn(ctx->rt, ifThen->file, ifThen->line, WARN_USE_BLOCK_STATEMENT, ifThen);
					}
				}
				astn ifElse = ast->stmt.step;
				if (ifElse != NULL && ifElse->kind != STMT_beg) {
					ast->stmt.step = expand2Statement(ctx, ifElse, 1);
					if (attr & ATTR_stat) {
						error(ctx->rt, ifElse->file, ifElse->line, WARN_USE_BLOCK_STATEMENT, ifElse);
					}
					else if (ifElse->kind != STMT_if) {
						warn(ctx->rt, ifElse->file, ifElse->line, WARN_USE_BLOCK_STATEMENT, ifElse);
					}
				}
				if (attr & ATTR_stat) {
					ast->kind = STMT_sif;
					attr &= ~ATTR_stat;
				}
			}
			break;

		case STMT_for:   // for (...)
			backToken(ctx, ast);
			ast = statement_for(ctx);
			if (ast != NULL) {
				ast->type = ctx->type_vid;
				if (attr & ATTR_stat) {
					ast->kind = STMT_sfor;
				}
			}
			break;

		case STMT_brk:   // break;
			skipToken(ctx, STMT_end, 1);
			ast->type = ctx->type_vid;
			for (int i = ctx->nest - 1; i >= 0; i -= 1) {
				if (ctx->scopeStack[i]->kind == STMT_for) {
					ast->jmp.scope = ctx->scope;
					ast->jmp.nest = i;
					break;
				}
			}
			break;

		case STMT_con:   // continue;
			skipToken(ctx, STMT_end, 1);
			ast->type = ctx->type_vid;
			for (int i = ctx->nest - 1; i >= 0; i -= 1) {
				if (ctx->scopeStack[i]->kind == STMT_for) {
					ast->jmp.scope = ctx->scope;
					ast->jmp.nest = i;
					break;
				}
			}
			break;

		case STMT_ret:   // return expression;
			if (skipToken(ctx, STMT_end, 0)) {
				// return;
				symn function = ctx->owner;
				if (function == NULL || !isFunction(function)) {
					// returning from a non-function
					error(ctx->rt, ast->file, ast->line, ERR_UNEXPECTED_TOKEN, ast);
					break;
				}
				symn result = function->params;
				if (result == NULL || result->type != ctx->type_vid) {
					// returning from a non-void function without an expression
					error(ctx->rt, ast->file, ast->line, ERR_UNEXPECTED_TOKEN, ast);
					break;
				}
				ast->ret.func = ctx->owner;
				ast->type = ctx->type_vid;
				check = ast->ret.value;
				break;
			}

			symn function = ctx->owner;
			astn result = initializer(ctx, function != NULL && isFunction(function) ? function->params : NULL);
			skipToken(ctx, STMT_end, 1);

			if (result == NULL || function == NULL || !isFunction(function)) {
				// returning from a non-function, or returning a statement?
				error(ctx->rt, ast->file, ast->line, ERR_UNEXPECTED_TOKEN, ast);
				break;
			}

			dieif(strcmp(function->params->name, tag_name_result) != 0, ERR_INTERNAL_ERROR);

			if (result->kind == STMT_beg) {
				result = expandInitializer(ctx, function->params, result);
				result->type = ctx->type_vid;
			}

			ast->ret.func = function;
			// leave the type of the assignment unset, so the returned value is checked against the result
			symn retType = result->kind == STMT_beg ? result->type : NULL;
			ast->ret.value = opNode(ctx, retType, ASGN_set, lnkNode(ctx, function->params), result);
			ast->ret.value->file = result->file;
			ast->ret.value->line = result->line;
			ast->type = ctx->type_vid;
			check = ast->ret.value;
			break;

		// type, enum and alias declaration
		case INLINE_kwd: // alias
			if (peekToken(ctx, OPER_fnc)) {
				goto expr;
			}
			if (peekToken(ctx, TOKEN_val)) {
				// `inline "file.cmpl";` may be documented (see doc_tag_inline),
				// even if the documentation is not retained, do not warn about it.
				doc = NULL;
			}
			backToken(ctx, ast);
			ast = declare_alias(ctx, attr, docNode);
			if (ast != NULL) {
				dieif(ast->kind != TOKEN_var, ERR_INTERNAL_ERROR);
				dieif(doc && ast->id.link->doc != doc, ERR_INTERNAL_ERROR);
				ast->type = ctx->type_rec;
				doc = NULL;
				//ast = expand2Statement(cc, ast, 0);
			}
			break;

		case RECORD_kwd: // struct
			if (peekToken(ctx, OPER_fnc)) {
				ast = expression(ctx, 0);
				if (ast == NULL) {
					error(ctx->rt, file, line, ERR_INVALID_TYPE, ast);
					break;
				}
				symn type = typeCheck(ctx, NULL, ast, 1);
				if (type == NULL) {
					error(ctx->rt, ast->file, ast->line, ERR_INVALID_TYPE, ast);
					type = ctx->type_vid;
				}
				ast = lnkNode(ctx, type);
				// todo: cleanup
				goto expr;
			}

			backToken(ctx, ast);
			ast = declare_record(ctx, attr, doc);
			if (ast != NULL) {
				dieif(ast->kind != TOKEN_var, ERR_INTERNAL_ERROR);
				logif(doc && ast->id.link->doc != doc, ERR_INTERNAL_ERROR);
				ast->type = ctx->type_rec;
				doc = NULL;
				//ast = expand2Statement(cc, ast, 0);
			}
			attr &= ~ATTR_stat;
			break;

		case ENUM_kwd:   // enum
			backToken(ctx, ast);
			ast = declare_enum(ctx, doc);
			if (ast != NULL) {
				dieif(ast->kind != TOKEN_var, ERR_INTERNAL_ERROR);
				dieif(doc && ast->id.link->doc != doc, ERR_INTERNAL_ERROR);
				ast->type = ctx->type_rec;
				doc = NULL;
				//ast = expand2Statement(cc, ast, 0);
			}
			break;

		expr:
		default:
			backToken(ctx, ast);
			ast = expression(ctx, 0);
			symn type = typeCheck(ctx, NULL, ast, 1);
			if (type == NULL) {
				const char *file = ast ? ast->file : ctx->file;
				const int line = ast ? ast->line : ctx->line;
				error(ctx->rt, file, line, ERR_INVALID_TYPE, ast);
				type = ctx->type_vid;
			}
			else if (pushBackTypeExpr(ctx, ast)) {
				ast = declaration(ctx, attr | ATTR_mut, NULL, doc);
				if (ast != NULL) {
					dieif(ast->kind != TOKEN_var, ERR_INTERNAL_ERROR);
					dieif(doc && ast->id.link->doc != doc, ERR_INTERNAL_ERROR);
					attr &= ~(ast->id.link->kind & MASK_attr);
					check = ast->id.link->init;
					type = ast->type;
					doc = NULL;
				}
			} else {
				check = ast;
				switch (ast->kind) {
					default:
						warn(ctx->rt, ast->file, ast->line, ERR_STATEMENT_EXPECTED, ast);
						break;

					case OPER_fnc:
						staticCall = (attr & ATTR_stat) != 0;
						attr &= ~ATTR_stat;
						// fall through

					case ASGN_set:
						ast = expand2Statement(ctx, ast, 0);
						type = ctx->type_vid;
						break;
				}
			}
			skipToken(ctx, STMT_end, 1);
			if (staticCall) {
				// execute the statement at compile time: `static assert(size > 0);`
				// it is executed by the code generator, when the types, constants and functions are known
				ast->type = type;
				if (!ctx->inStaticIfFalse) {
					if (ctx->staticTail != NULL) {
						ctx->staticTail->next = ast;
					} else {
						ctx->staticHead = ast;
					}
					ctx->staticTail = ast;
				}
				// nothing to execute at run time
				check = NULL;
				ast = NULL;
			}
			if (ast != NULL) {
				ast->type = type;
			}
			break;
	}

	if (ast != NULL) {
		// raise an error if a statement is inside a record declaration
		if (ctx->owner && !isFunction(ctx->owner) && isTypename(ctx->owner)) {
			if (ast->kind > STMT_beg && ast->kind <= STMT_end && ast->kind != STMT_sif) {
				error(ctx->rt, ast->file, ast->line, ERR_DECLARATION_EXPECTED" in %T", ast, ctx->owner);
			}
		}
	}
	// type check
	if (check != NULL) {
		check->type = typeCheck(ctx, NULL, check, 1);
	}

	if (ast != NULL) {
		file = ast->file;
		line = ast->line;
	}
	if (doc != NULL) {
		// preserve the text (when documentation is being collected) instead
		// of just losing it, but still flag the pattern: a doc-comment right
		// before an ordinary, non-declaring statement is unusual.
		declareDocSymbol(ctx, docNode, NULL, doc_tag_statement);
		warn(ctx->rt, file, line, ERR_INVALID_DOC_COMMENT);
	}
	if (attr != 0) {
		error(ctx->rt, file, line, ERR_UNEXPECTED_ATTR, attr);
	}

	return ast;
}

astn ccAddUnit(ccContext ctx, const char *file, int line, char *text) {
	int nest = ctx->nest;
	if (ccParse(ctx, file, line, text) != 0) {
		error(ctx->rt, NULL, 0, ERR_OPENING_FILE, file);
		return NULL;
	}

	astn unit = statement_list(ctx);
	if (unit != NULL) {
		unit = expand2Statement(ctx, unit, 1);

		// add parsed unit to module
		if (ctx->root != NULL && ctx->root->kind == STMT_beg) {
			addTail(ctx->root, unit);
		}
	} else {
		// in case of an empty file return an empty statement
		unit = newAstn(ctx, STMT_beg);
	}

	if (ccParse(ctx, NULL, 0, NULL) != 0) {
		return NULL;
	}
	if (nest != ctx->nest) {
		return NULL;
	}
	return unit;
}

symn ccAddCall(ccContext ctx, vmError call(nfcContext), const char *proto) {
	//~ from: int64 zxt(int64 val, int offs, int bits)
	//~ make: inline zxt(int64 val, int offs, int bits) = nfc(42);
	if (call == NULL || proto == NULL) {
		fatal(ERR_INTERNAL_ERROR);
		return NULL;
	}

	int nest = ctx->nest;
	if (ccParse(ctx, NULL, 0, (char*)proto) != 0) {
		dbgTrace(ERR_INTERNAL_ERROR);
		return NULL;
	}

	astn args = NULL;
	astn init = declaration(ctx, KIND_def, &args, type_doc_builtin);

	rtContext rt = ctx->rt;
	if (ccParse(ctx, NULL, 0, NULL) != 0) {
		error(rt, NULL, 0, ERR_INVALID_DECLARATION, proto);
		return NULL;
	}
	if (init == NULL || init->kind != TOKEN_var) {
		error(rt, NULL, 0, ERR_INVALID_DECLARATION, proto);
		return NULL;
	}
	symn sym = init->id.link;
	if (sym == NULL) {
		error(rt, NULL, 0, ERR_INVALID_DECLARATION, proto);
		return NULL;
	}
	if (nest != ctx->nest) {
		error(rt, NULL, 0, ERR_INVALID_DECLARATION, proto);
		return NULL;
	}

	// allocate nodes
	rt->_end -= sizeof(struct list);
	list lst = (list) rt->_end;

	rt->_beg = padPointer(rt->_beg, vm_mem_align);
	libc nfc = (libc) rt->_beg;
	rt->_beg += sizeof(struct libc);

	if(rt->_beg >= rt->_end) {
		fatal(ERR_MEMORY_OVERRUN);
		return NULL;
	}

	size_t nfcPos = 0;
	if (ctx->native != NULL) {
		libc last = (libc) ctx->native->data;
		nfcPos = last->offs + 1;
	}
	lst->data = (void *) nfc;
	lst->next = ctx->native;
	ctx->native = lst;

	init = newAstn(ctx, TOKEN_opc);
	init->type = sym->type;
	init->opc.code = opc_nfc;
	init->opc.args = nfcPos;

	sym->kind = ATTR_stat | KIND_def | (sym->kind & ATTR_mut);
	sym->init = init;

	// update the native call
	nfc->proto = proto;
	nfc->call = call;
	nfc->sym = sym;
	nfc->offs = nfcPos;
	nfc->out = 0;
	nfc->in = 0;

	if (isInvokable(sym)) {
		init->type = sym->params->type;
		sym->params->kind = (sym->params->kind & MASK_attr) | KIND_def;
		for (symn param = sym->params->next; param != NULL; param = param->next) {
			// TODO: param->kind = (param->kind & MASK_attr) | KIND_def;
			param->tag = NULL;

			// the result of a native function is not pushed to the stack
			param->offs -= sym->params->size;

			// input is the highest parameter offset
			if (nfc->in < param->offs) {
				nfc->in = param->offs;
			}
		}
		nfc->in /= vm_stk_align;
		nfc->out = sym->params->size / vm_stk_align;
	}
	else {
		nfc->out = sym->type->size / vm_stk_align;
	}

	dbgInfo("nfc: %02X, in: %U, out: %U, func: %T", (uint64_t) nfcPos, (uint64_t) nfc->in, (uint64_t) nfc->out, nfc->sym);
	return sym;
}
