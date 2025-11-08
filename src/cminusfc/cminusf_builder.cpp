#include "cminusf_builder.hpp"

#define CONST_FP(num) ConstantFP::get((float)num, module.get())
#define CONST_INT(num) ConstantInt::get(num, module.get())

// types
Type *VOID_T;
Type *INT1_T;
Type *INT32_T;
Type *INT32PTR_T;
Type *FLOAT_T;
Type *FLOATPTR_T;

bool promote(IRBuilder *builder, Value **l_val_p, Value **r_val_p) {
    bool is_int = false;
    auto &l_val = *l_val_p;
    auto &r_val = *r_val_p;
    if (l_val->get_type() == r_val->get_type()) {
        is_int = l_val->get_type()->is_integer_type();
    } else {
        if (l_val->get_type()->is_integer_type()) {
            l_val = builder->create_sitofp(l_val, FLOAT_T);
        } else {
            r_val = builder->create_sitofp(r_val, FLOAT_T);
        }
    }
    return is_int;
}

/*
 * use CminusfBuilder::Scope to construct scopes
 * scope.enter: enter a new scope
 * scope.exit: exit current scope
 * scope.push: add a new binding to current scope
 * scope.find: find and return the value bound to the name
 */

Value* CminusfBuilder::visit(ASTProgram &node) {
    VOID_T = module->get_void_type();
    INT1_T = module->get_int1_type();
    INT32_T = module->get_int32_type();
    INT32PTR_T = module->get_int32_ptr_type();
    FLOAT_T = module->get_float_type();
    FLOATPTR_T = module->get_float_ptr_type();

    Value *ret_val = nullptr;
    for (auto &decl : node.declarations) {
        ret_val = decl->accept(*this);
    }
    return ret_val;
}

Value* CminusfBuilder::visit(ASTNum &node) {
    if (node.type == TYPE_INT) {
        return CONST_INT(node.i_val);
    }
    return CONST_FP(node.f_val);
}

Value* CminusfBuilder::visit(ASTVarDeclaration &node) {
    Type *elem_ty = (node.type == TYPE_INT) ? INT32_T : FLOAT_T;
    Type *var_ty = elem_ty;

    // 数组声明：num 语法上应为常量
    if (node.num != nullptr) {
        auto *num_v = node.num->accept(*this);
        if (num_v->get_type()->is_float_type())
            num_v = builder->create_fptosi(num_v, INT32_T);
        auto *const_len = dynamic_cast<ConstantInt*>(num_v);
        assert(const_len && "array size must be a constant integer");
        int n = const_len->get_value();
        assert(n > 0 && "array size must be > 0");
        var_ty = ArrayType::get(elem_ty, n);
    }

    if (scope.in_global()) {
        // 全局变量：默认全 0
        Constant *init = nullptr;
        if (!var_ty->is_array_type()) {
            if (elem_ty->is_integer_type()) init = CONST_INT(0);
            else init = CONST_FP(0.0);
        } else {
            // 你的 GlobalVariable::create 使用 init=nullptr 表示 zeroinit
            init = nullptr;
        }

        // 注意参数顺序：(name, module, type, is_const, init)
        auto *gv = GlobalVariable::create(
            node.id,
            module.get(),
            var_ty,
            /*is_const=*/false,
            init
        );
        auto ok = scope.push(node.id, gv);
        assert(ok && "redefinition in global scope");
        return gv;
    } else {
        // 局部：alloca，用唯一本地名避免 SSA 冲突
        auto *alloca_inst = builder->create_alloca(var_ty);
        alloca_inst->set_name(fresh_local_name(node.id));

        // 可选清零（大多数测例不要求对局部数组显式清零）
        if (!var_ty->is_array_type()) {
            if (elem_ty->is_integer_type())
                builder->create_store(CONST_INT(0), alloca_inst);
            else
                builder->create_store(CONST_FP(0.0), alloca_inst);
        }
        auto ok = scope.push(node.id, alloca_inst);
        assert(ok && "redefinition in local scope");
        return alloca_inst;
    }
}

Value* CminusfBuilder::visit(ASTFunDeclaration &node) {
    FunctionType *fun_type;
    Type *ret_type;
    std::vector<Type *> param_types;
    if (node.type == TYPE_INT)
        ret_type = INT32_T;
    else if (node.type == TYPE_FLOAT)
        ret_type = FLOAT_T;
    else
        ret_type = VOID_T;

    for (auto &param : node.params) {
        if (param->type == TYPE_INT) {
            if (param->isarray) {
                param_types.push_back(INT32PTR_T);
            } else {
                param_types.push_back(INT32_T);
            }
        } else {
            if (param->isarray) {
                param_types.push_back(FLOATPTR_T);
            } else {
                param_types.push_back(FLOAT_T);
            }
        }
    }

    fun_type = FunctionType::get(ret_type, param_types);
    auto func = Function::create(fun_type, node.id, module.get());
    {
        auto ok = scope.push(node.id, func);
        assert(ok && "redefinition in global scope (function)");
    }
    context.func = func;

    auto funBB = BasicBlock::create(module.get(), "entry", func);
    builder->set_insert_point(funBB);

    context.name_seq.clear();

    scope.enter();
    context.pre_enter_scope = true;

    // 将形参搬到各自的栈槽（alloca 在 visit(ASTParam) 中创建）
    std::vector<Value *> args;
    for (auto &arg : func->get_args()) {
        args.push_back(&arg);
    }
    for (unsigned int i = 0; i < node.params.size(); ++i) {
        auto* param_slot = node.params[i]->accept(*this);  // allocas（用唯一本地名）
        builder->create_store(args[i], param_slot);
        auto ok = scope.push(node.params[i]->id, param_slot);
        assert(ok && "redefinition in parameter scope");
    }

    node.compound_stmt->accept(*this);

    // 修复：使用 is_terminated() 而不是 get_terminator() 来检查基本块是否已经终止
    if (!builder->get_insert_block()->is_terminated()) {
        if (context.func->get_return_type()->is_void_type())
            builder->create_void_ret();
        else if (context.func->get_return_type()->is_float_type())
            builder->create_ret(CONST_FP(0.0));
        else
            builder->create_ret(CONST_INT(0));
    }
    scope.exit();
    return nullptr;
}

Value* CminusfBuilder::visit(ASTParam &node) {
    if (node.isarray) {
        Type *ptr_ty = (node.type == TYPE_INT) ? INT32PTR_T : FLOATPTR_T;
        auto *slot = builder->create_alloca(ptr_ty);
        slot->set_name(fresh_local_name(node.id));  // 唯一名
        return slot;
    } else {
        Type *ty = (node.type == TYPE_INT) ? INT32_T : FLOAT_T;
        auto *slot = builder->create_alloca(ty);
        slot->set_name(fresh_local_name(node.id));  // 唯一名
        return slot;
    }
}

Value* CminusfBuilder::visit(ASTCompoundStmt &node) {
    // 函数体最外层已经在 FunDeclaration 中 enter 过
    bool need_enter = !context.pre_enter_scope;
    if (need_enter) scope.enter();
    context.pre_enter_scope = false;

    for (auto &decl : node.local_declarations) {
        decl->accept(*this);
    }

    for (auto &stmt : node.statement_list) {
        stmt->accept(*this);
        if (builder->get_insert_block()->is_terminated())  // 已经终止就不再插入
            break;
    }

    if (need_enter) scope.exit();
    return nullptr;
}

Value* CminusfBuilder::visit(ASTExpressionStmt &node) {
    if (node.expression != nullptr) {
        return node.expression->accept(*this);
    }
    return nullptr;
}

Value* CminusfBuilder::visit(ASTSelectionStmt &node) {
    auto *ret_val = node.expression->accept(*this);
    auto *trueBB = BasicBlock::create(module.get(), "", context.func);
    BasicBlock *falseBB{};
    auto *contBB = BasicBlock::create(module.get(), "", context.func);
    Value *cond_val = nullptr;
    if (ret_val->get_type()->is_integer_type()) {
        cond_val = builder->create_icmp_ne(ret_val, CONST_INT(0));
    } else {
        cond_val = builder->create_fcmp_ne(ret_val, CONST_FP(0.));
    }

    if (node.else_statement == nullptr) {
        builder->create_cond_br(cond_val, trueBB, contBB);
    } else {
        falseBB = BasicBlock::create(module.get(), "", context.func);
        builder->create_cond_br(cond_val, trueBB, falseBB);
    }

    builder->set_insert_point(trueBB);
    node.if_statement->accept(*this);
     if (!builder->get_insert_block()->is_terminated()) {
        builder->create_br(contBB);
    }

    if (node.else_statement != nullptr) {
        builder->set_insert_point(falseBB);
        node.else_statement->accept(*this);
        if (!builder->get_insert_block()->is_terminated()) {
            builder->create_br(contBB);
        }
    }

    builder->set_insert_point(contBB);
    return nullptr;
}

Value* CminusfBuilder::visit(ASTIterationStmt &node) {
    // while (expr) stmt
    auto *func = context.func;

    auto *condBB = BasicBlock::create(module.get(), "", func);
    auto *bodyBB = BasicBlock::create(module.get(), "", func);
    auto *endBB  = BasicBlock::create(module.get(), "", func);

    // 跳到 cond
    builder->create_br(condBB);

    // cond
    builder->set_insert_point(condBB);
    {
        auto *cond_v = node.expression->accept(*this);
        Value *cond_i1 = nullptr;
        if (cond_v->get_type()->is_integer_type()) {
            cond_i1 = builder->create_icmp_ne(cond_v, CONST_INT(0));
        } else {
            cond_i1 = builder->create_fcmp_ne(cond_v, CONST_FP(0.0));
        }
        builder->create_cond_br(cond_i1, bodyBB, endBB);
    }

    // body
    builder->set_insert_point(bodyBB);
    node.statement->accept(*this);
    if (!builder->get_insert_block()->is_terminated()) {
        builder->create_br(condBB);
    }

    // end
    builder->set_insert_point(endBB);
    return nullptr;
}

Value* CminusfBuilder::visit(ASTReturnStmt &node) {
    if (node.expression == nullptr) {
        builder->create_void_ret();
    } else {
        auto *fun_ret_type =
            context.func->get_function_type()->get_return_type();
        auto *ret_val = node.expression->accept(*this);
        if (fun_ret_type != ret_val->get_type()) {
            if (fun_ret_type->is_integer_type()) {
                ret_val = builder->create_fptosi(ret_val, INT32_T);
            } else {
                ret_val = builder->create_sitofp(ret_val, FLOAT_T);
            }
        }

        builder->create_ret(ret_val);
    }

    return nullptr;
}

Value* CminusfBuilder::visit(ASTVar &node) {
    Value* baseAddr = this->scope.find(node.id);
    Type* alloctype = nullptr;

    if (baseAddr->is<AllocaInst>()) {
        alloctype = baseAddr->as<AllocaInst>()->get_alloca_type();
    } else {
        // GlobalVariable 的类型是 pointer to real_ty
        alloctype = baseAddr->as<GlobalVariable>()->get_type()->get_pointer_element_type();
    }

    if (node.expression) {
        bool original_require_lvalue = context.require_lvalue;
        context.require_lvalue = false;
        auto idx = node.expression->accept(*this);
        context.require_lvalue = original_require_lvalue;

        if (idx->get_type()->is_float_type()) {
            idx = builder->create_fptosi(idx, INT32_T);
        } else if (idx->get_type()->is_int1_type()) {
            idx = builder->create_zext(idx, INT32_T);
        }

        // 负下标检测
        auto right_bb = BasicBlock::create(module.get(), "", context.func);
        auto wrong_bb = BasicBlock::create(module.get(), "", context.func);
        auto cond_neg = builder->create_icmp_ge(idx, CONST_INT(0));
        builder->create_cond_br(cond_neg, right_bb, wrong_bb);

        auto wrong = scope.find("neg_idx_except");
        builder->set_insert_point(wrong_bb);
        builder->create_call(wrong, {});
        builder->create_br(right_bb);

        builder->set_insert_point(right_bb);

        // 计算元素地址
        if (alloctype->is_pointer_type()) { // 形参数组：T** 的栈槽里放着 T*
            baseAddr = builder->create_load(baseAddr);
            baseAddr = builder->create_gep(baseAddr, {idx});
        } else if (alloctype->is_array_type()) { // 真数组对象：alloca [N x T] / 全局 [N x T]
            baseAddr = builder->create_gep(baseAddr, {CONST_INT(0), idx});
        }

        if (context.require_lvalue) {
            context.require_lvalue = false;
            return baseAddr;
        } else {
            baseAddr = builder->create_load(baseAddr);
            return baseAddr;
        }
    } else {
        // 标量或数组整体（仅函数实参位置允许把数组名当作 T* 传递）
        if (context.require_lvalue) {
            context.require_lvalue = false;
            return baseAddr;
        } else {
            if (alloctype->is_array_type()) {
                // 数组名作右值：退化为 &a[0]
                return builder->create_gep(baseAddr, {CONST_INT(0), CONST_INT(0)});
            } else {
                return builder->create_load(baseAddr);
            }
        }
    }
}

Value* CminusfBuilder::visit(ASTAssignExpression &node) {
    auto *expr_result = node.expression->accept(*this);

    // 要拿到“左值地址”
    context.require_lvalue = true;
    auto *var_addr = node.var->accept(*this);
    context.require_lvalue = false;

    // 以“目标类型”为准来决定是否、以及如何转换
    auto *target_ty = var_addr->get_type()->get_pointer_element_type();
    if (target_ty != expr_result->get_type()) {
        if (target_ty->is_integer_type()) {
            // 目标是 int：不管右值是不是 float，都统一转成 int
            if (expr_result->get_type()->is_float_type())
                expr_result = builder->create_fptosi(expr_result, INT32_T);
            else if (expr_result->get_type()->is_int1_type())
                expr_result = builder->create_zext(expr_result, INT32_T);
            // 其余（本来就是 i32）就不动
        } else {
            // 目标是 float：统一转成 float
            if (expr_result->get_type()->is_integer_type())
                expr_result = builder->create_sitofp(expr_result, FLOAT_T);
            // 其余（本来就是 float）就不动
        }
    }

    builder->create_store(expr_result, var_addr);
    return expr_result;
}


Value* CminusfBuilder::visit(ASTSimpleExpression &node) {
    if (node.additive_expression_r == nullptr) {
        // 只有一个加法表达式
        return node.additive_expression_l->accept(*this);
    }

    // 比较：lhs relop rhs
    auto *l = node.additive_expression_l->accept(*this);
    auto *r = node.additive_expression_r->accept(*this);
    bool is_int = promote(&*builder, &l, &r);

    Value *cmp = nullptr;
    switch (node.op) {
        case OP_LE:
            if (is_int) cmp = builder->create_icmp_le(l, r);
            else        cmp = builder->create_fcmp_le(l, r);
            break;
        case OP_LT:
            if (is_int) cmp = builder->create_icmp_lt(l, r);
            else        cmp = builder->create_fcmp_lt(l, r);
            break;
        case OP_GE:
            if (is_int) cmp = builder->create_icmp_ge(l, r);
            else        cmp = builder->create_fcmp_ge(l, r);
            break;
        case OP_GT:
            if (is_int) cmp = builder->create_icmp_gt(l, r);
            else        cmp = builder->create_fcmp_gt(l, r);
            break;
        case OP_EQ:
            if (is_int) cmp = builder->create_icmp_eq(l, r);
            else        cmp = builder->create_fcmp_eq(l, r);
            break;
        case OP_NEQ:
            if (is_int) cmp = builder->create_icmp_ne(l, r);
            else        cmp = builder->create_fcmp_ne(l, r);
            break;
        default:
            assert(false && "unknown RelOp");
    }
    // Cminusf 的布尔值用 i32 的 0/1 表示
    return builder->create_zext(cmp, INT32_T);
}

Value* CminusfBuilder::visit(ASTAdditiveExpression &node) {
    if (node.additive_expression == nullptr) {
        return node.term->accept(*this);
    }

    auto *l_val = node.additive_expression->accept(*this);
    auto *r_val = node.term->accept(*this);
    bool is_int = promote(&*builder, &l_val, &r_val);
    Value *ret_val = nullptr;
    switch (node.op) {
    case OP_PLUS:
        if (is_int) {
            ret_val = builder->create_iadd(l_val, r_val);
        } else {
            ret_val = builder->create_fadd(l_val, r_val);
        }
        break;
    case OP_MINUS:
        if (is_int) {
            ret_val = builder->create_isub(l_val, r_val);
        } else {
            ret_val = builder->create_fsub(l_val, r_val);
        }
        break;
    }
    return ret_val;
}

Value* CminusfBuilder::visit(ASTTerm &node) {
    if (node.term == nullptr) {
        return node.factor->accept(*this);
    }

    auto *l_val = node.term->accept(*this);
    auto *r_val = node.factor->accept(*this);
    bool is_int = promote(&*builder, &l_val, &r_val);

    Value *ret_val = nullptr;
    switch (node.op) {
    case OP_MUL:
        if (is_int) {
            ret_val = builder->create_imul(l_val, r_val);
        } else {
            ret_val = builder->create_fmul(l_val, r_val);
        }
        break;
    case OP_DIV:
        if (is_int) {
            ret_val = builder->create_isdiv(l_val, r_val);
        } else {
            ret_val = builder->create_fdiv(l_val, r_val);
        }
        break;
    }
    return ret_val;
}

Value* CminusfBuilder::visit(ASTCall &node) {
    auto *func = dynamic_cast<Function *>(scope.find(node.id));
    std::vector<Value *> args;
    auto param_type = func->get_function_type()->param_begin();
    for (auto &arg : node.args) {
        auto *arg_val = arg->accept(*this);
        if (!arg_val->get_type()->is_pointer_type() &&
            *param_type != arg_val->get_type()) {
            if (arg_val->get_type()->is_integer_type()) {
                arg_val = builder->create_sitofp(arg_val, FLOAT_T);
            } else {
                arg_val = builder->create_fptosi(arg_val, INT32_T);
            }
        }
        args.push_back(arg_val);
        param_type++;
    }

    return builder->create_call(static_cast<Function *>(func), args);
}
