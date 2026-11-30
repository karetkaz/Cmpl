#include "tree.h"
#include "type.h"
#include "compiler.h"
#include "printer.h"

const struct tokenRec token_tbl[256] = {
#define TOKEN_DEF(Name, Type, Args, Op, Text) {Text, Op, Type, Args},
#include "token.i"
};

//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ create and recycle node
astn newAstn(ccContext ctx, ccToken kind) {
	astn result = ctx->tokenPool;
	rtContext rt = ctx->rt;

	dieif(rt->vm.nfc, "Can not create symbols while generating bytecode");

	if (result == NULL) {
		// allocate memory from temporary storage.
		rt->_end -= sizeof(struct astNode);
		if (rt->_beg >= rt->_end) {
			fatal(ERR_MEMORY_OVERRUN);
			return NULL;
		}
		result = (astn) rt->_end;
	}
	else {
		ctx->tokenPool = result->next;
	}

	memset(result, 0, sizeof(struct astNode));
	result->kind = kind;
	return result;
}

astn dupNode(ccContext ctx, astn node) {
	astn result = newAstn(ctx, node->kind);
	*result = *node;
	return result;
}

void recycle(ccContext ctx, astn node) {
	dieif(ctx->rt->vm.nfc, "Compiler state closed");
	if (node == NULL) {
		return;
	}
	node->next = ctx->tokenPool;
	ctx->tokenPool = node;
}

//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ make a constant valued node
astn intNode(ccContext ctx, int64_t value) {
	astn ast = newAstn(ctx, TOKEN_val);
	if (ast != NULL) {
		ast->type = ctx->type_i64;
		ast->cInt = value;
	}
	return ast;
}

astn fltNode(ccContext ctx, float64_t value) {
	astn ast = newAstn(ctx, TOKEN_val);
	if (ast != NULL) {
		ast->type = ctx->type_f64;
		ast->cFlt = value;
	}
	return ast;
}

astn strNode(ccContext ctx, const char *value) {
	astn ast = newAstn(ctx, TOKEN_val);
	if (ast != NULL) {
		ast->type = ctx->type_str;
		ast->id.name = value;
		ast->id.hash = -1;
	}
	return ast;
}

astn lnkNode(ccContext ctx, symn ref) {
	astn result = newAstn(ctx, TOKEN_var);
	if (result != NULL) {
		result->type = isTypename(ref) ? ref : ref->type;
		result->id.name = ref->name;
		result->id.link = ref;
		result->id.hash = -1;
	}
	return result;
}

astn opNode(ccContext ctx, symn type, ccToken kind, astn lhs, astn rhs) {
	astn result = newAstn(ctx, kind);
	if (result != NULL) {
		result->op.lhso = lhs;
		result->op.rhso = rhs;
		result->type = type;
	}
	return result;
}

//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ get value of constant node
int bolValue(astn ast) {
	if (ast != NULL && ast->type != NULL && ast->kind == TOKEN_val) {
		switch (refCast(ast->type)) {
			default:
				break;

			case CAST_bit:
			case CAST_i32:
			case CAST_i64:
			case CAST_u32:
			case CAST_u64:
				return ast->cInt != 0;

			case CAST_f32:
			case CAST_f64:
				return ast->cFlt != 0;
		}
	}
	fatal(ERR_INVALID_CONST_EXPR, ast);
	return 0;
}

int64_t intValue(astn ast) {
	if (ast != NULL && ast->type != NULL && ast->kind == TOKEN_val) {
		switch (refCast(ast->type)) {
			default:
				break;

			case CAST_bit:
			case CAST_i32:
			case CAST_i64:
			case CAST_u32:
			case CAST_u64:
			case CAST_ptr:
				return ast->cInt;

			case CAST_f32:
			case CAST_f64:
				return (int64_t) ast->cFlt;
		}
	}
	fatal(ERR_INVALID_CONST_EXPR, ast);
	return 0;
}

float64_t fltValue(astn ast) {
	if (ast != NULL && ast->type != NULL && ast->kind == TOKEN_val) {
		switch (refCast(ast->type)) {
			default:
				break;

			case CAST_bit:
			case CAST_i32:
			case CAST_i64:
			case CAST_u32:
			case CAST_u64:
				return (float64_t) ast->cInt;

			case CAST_f32:
			case CAST_f64:
				return ast->cFlt;
		}
	}
	fatal(ERR_INVALID_CONST_EXPR, ast);
	return 0;
}

//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ utility functions

symn linkOf(astn ast, int follow) {
	if (ast == NULL) {
		return NULL;
	}

	if (ast->kind == INLINE_kwd) {
		return ast->type;
	}
	if (ast->kind == RECORD_kwd) {
		return ast->type;
	}
	if (ast->kind == OPER_fnc) {
		if (ast->op.lhso == NULL) {
			// (rand(9.7)) => rand
			return linkOf(ast->op.rhso, follow);
		}
		// rand(9.7) => rand
		//return linkOf(ast->op.lhso);
	}

	if (ast->kind == OPER_dot) {
		// int.size => size
		return linkOf(ast->op.rhso, follow);
	}

	if (ast->kind == OPER_adr) {
		// &buff => buff
		return linkOf(ast->op.rhso, 0);
	}

	if (ast->kind == PNCT_dot3) {
		// ...buff => buff
		return linkOf(ast->op.rhso, 0);
	}

	if (ast->kind == TOKEN_var) {
		symn lnk = ast->id.link;
		if (!follow) {
			return lnk;
		}
		while (lnk != NULL) {
			if (lnk->kind != KIND_def) {
				break;
			}
			if (lnk->init == NULL || lnk->init->kind != TOKEN_var) {
				break;
			}
			lnk = linkOf(lnk->init, follow);
		}
		return lnk;
	}

	return NULL;
}

void addUsage(symn sym, astn tag) {
	if (sym == NULL || tag == NULL) {
		return;
	}
	if (tag->id.used != NULL) {
#ifdef DEBUGGING	// extra check: if this node is linked (.used) it must be in the list
		astn usage;
		for (usage = sym->use; usage; usage = usage->id.used) {
			if (usage == tag) {
				break;
			}
		}
		logif(usage == NULL, ERR_INTERNAL_ERROR);
#endif
		return;
	}
	if (sym->use != tag) {
		tag->id.used = sym->use;
		sym->use = tag;
	}
}

int isTypeExpr(astn ast) {
	if (ast == NULL) {
		return 0;
	}

	switch (ast->kind) {
		default:
			break;

		case OPER_dot:
			return isTypeExpr(ast->op.lhso) && isTypeExpr(ast->op.rhso);

		case TOKEN_var:
			return ast->id.link && isTypename(ast->id.link);
	}

	return 0;
}

/// Check if the expression is (a member of) the value of an enumeration: `Enum.value.member`
static int isEnumValueAst(astn ast) {
	while (ast != NULL) {
		if (ast->type != NULL && isEnumType(ast->type)) {
			return 1;
		}
		switch (ast->kind) {
			default:
				return 0;

			case OPER_fnc:
				if (ast->op.lhso != NULL) {
					return 0;
				}
				ast = ast->op.rhso;
				break;

			case OPER_dot:
				// static member: `Type.value`, instance member: `value.member`
				ast = isTypeExpr(ast->op.lhso) ? ast->op.rhso : ast->op.lhso;
				break;

			case OPER_idx:
				ast = ast->op.lhso;
				break;

			case TOKEN_var: {
				symn link = ast->id.link;
				if (link == NULL) {
					return 0;
				}
				if (isEnumTable(link)) {
					// table of an anonymous enumeration: `enum: Record { Value: {...} }`
					return 1;
				}
				if (!isInline(link) || isInvokable(link) || link->init == NULL) {
					return 0;
				}
				// values of an anonymous enumeration are inline references to the table
				ast = link->init;
				break;
			}
		}
	}
	return 0;
}

/// The dictionary of a lookup by key: `dictionary[key]` => `((Value[*])(.dictLookup(dictionary, type, key, required)))[0]`
static astn dictLookupAst(astn ast) {
	while (ast != NULL && ast->kind == OPER_fnc && ast->op.lhso == NULL) {
		// parenthesised expression or cast
		ast = ast->op.rhso;
	}
	if (ast == NULL || ast->kind != OPER_fnc || ast->op.lhso->kind != TOKEN_var) {
		return NULL;
	}
	symn lookup = ast->op.lhso->id.link;
	if (lookup == NULL || lookup->name == NULL || *lookup->name != '.') {
		return NULL;
	}
	if (strcmp(lookup->name, tag_dict_lookup) != 0 && strcmp(lookup->name, tag_dict_lookup_int) != 0) {
		return NULL;
	}
	// the first argument
	astn args = ast->op.rhso;
	while (args != NULL && args->kind == OPER_com) {
		args = args->op.lhso;
	}
	return args;
}

/// Check if the expression can be changed: assigned, or referenced as mutable
/// @param elements the elements of the array are changed, not the array itself (the reference to them).
static int isMutableAst(astn ast, int elements) {
	if (ast == NULL) {
		return 0;
	}

	switch (ast->kind) {
		default:
			break;

		case OPER_adr:
			return isMutableAst(ast->op.rhso, elements);

		case OPER_idx: {
			astn dict = dictLookupAst(ast->op.lhso);
			if (dict != NULL) {
				// value of a dictionary: `dictionary[key]`
				return isMutableAst(dict, 1);
			}
			// element or slice of the array: `array[index]`, `array[from ... to]`
			return isMutableAst(ast->op.lhso, 1);
		}

		case OPER_dot:
			if (isEnumValueAst(ast->op.lhso)) {
				// values of an enumeration are constants
				return 0;
			}
			if (ast->op.rhso != NULL && ast->op.rhso->kind == TOKEN_var && ast->op.rhso->id.link != NULL) {
				symn member = ast->op.rhso->id.link;
				symn type = ast->op.lhso->type;
				if (!isVariable(member) || isStatic(member) || member->type == NULL) {
					// static member: `Type.member`, `instance.member`
					return isMutableAst(ast->op.rhso, elements);
				}
				if (isArrayType(member->type) ? !isFixedSizeArray(member->type) : isIndirect(member->type)) {
					// slice, pointer or object: the member is a reference
					if (elements) {
						return isMutable(member);
					}
					// the reference is replaced, the record containing it is changed
				}
				else if (!isMutable(member)) {
					// constant member
					return 0;
				}
				else if (isIndirect(member)) {
					// mutable reference: the referenced variable is changed, not the record
					return 1;
				}
				if (type != NULL && isIndirect(type)) {
					// member of an object, the variable is a reference to the instance
					return 1;
				}
				// the members of a record are mutable if the record is mutable
				return isMutableAst(ast->op.lhso, 0);
			}
			return isMutableAst(ast->op.rhso, elements);

		case TOKEN_var:
			if (ast->id.link != NULL) {
				symn link = ast->id.link;
				switch (link->kind & MASK_kind) {
					case KIND_def:
					case KIND_typ:
					case KIND_fun:
						if (isInvokable(link)) {
							// mutable function means it is not pure
							break;
						}
						// fall through
					case KIND_var:
						return isMutable(link);
				}
			}
			break;
	}

	return 0;
}
int isMutableVar(astn ast) {
	return isMutableAst(ast, 0);
}

int isConstRef(astn ast, int elements) {
	astn root = ast;
	while (root != NULL) {
		if (root->kind == OPER_adr) {
			root = root->op.rhso;
			continue;
		}
		if (root->kind == OPER_idx) {
			root = root->op.lhso;
			continue;
		}
		if (root->kind == OPER_dot) {
			symn member = linkOf(root->op.rhso, 0);
			if (member != NULL && isVariable(member) && !isStatic(member)) {
				root = root->op.lhso;
				continue;
			}
			root = root->op.rhso;
			continue;
		}
		break;
	}
	if (root == NULL || root->kind != TOKEN_var || root->id.link == NULL || !isVariable(root->id.link)) {
		// not a variable: literal, function call, ...
		return 0;
	}
	return !isMutableAst(ast, elements);
}

int isOptionalVar(astn ast) {
	if (ast == NULL) {
		return 0;
	}

	switch (ast->kind) {
		default:
			break;

		case OPER_idx:
			return isOptionalVar(ast->op.lhso);

		case OPER_dot:
			return isOptionalVar(ast->op.rhso);

		case TOKEN_var:
			if (ast->id.link == NULL) {
				break;
			}
			return isOptional(ast->id.link);
	}

	return 0;
}

astn argNode(ccContext ctx, astn lhs, astn rhs) {
	if (lhs == NULL) {
		return rhs;
	}
	return opNode(ctx, ctx->type_vid, OPER_com, lhs, rhs);
}

astn chainArgs(astn args) {
	if (args == NULL) {
		return NULL;
	}
	if (args->kind == OPER_com) {
		astn lhs = chainArgs(args->op.lhso);
		astn rhs = chainArgs(args->op.rhso);
		args = lhs;
		while (lhs->next != NULL) {
			lhs = lhs->next;
		}
		lhs->next = rhs;
	} else {
		args->next = NULL;
	}
	return args;
}
