#include "GlobalVariable.hpp"
#include "IRprinter.hpp"

GlobalVariable::GlobalVariable(std::string name, Module *m, Type *ty,
                               bool is_const, Constant *init)
    : User(ty, name), is_const_(is_const), init_val_(init) {
    m->add_global_variable(this);
    if (init) {
        this->add_operand(init);
    }
} // global操作数为initval

GlobalVariable *GlobalVariable::create(std::string name, Module *m, Type *ty,
                                       bool is_const,
                                       Constant *init = nullptr) {
    return new GlobalVariable(name, m, PointerType::get(ty), is_const, init);
}

std::string GlobalVariable::print() {
    std::string global_val_ir;
    
    // 安全检查
    if (this == nullptr) {
        return "; null global variable\n";
    }
    
    if (this->get_type() == nullptr) {
        return "; global variable with null type\n";
    }
    
    Type *element_type = nullptr;
    try {
        element_type = this->get_type()->get_pointer_element_type();
    } catch (...) {
        return "; failed to get element type\n";
    }
    
    if (element_type == nullptr) {
        return "; null element type\n";
    }
    
    // 构建输出字符串
    global_val_ir += "@";
    global_val_ir += this->get_name();
    global_val_ir += " = ";
    global_val_ir += (this->is_const() ? "constant " : "global ");
    global_val_ir += element_type->print();
    global_val_ir += " ";
    
    if (this->get_init() != nullptr) {
        try {
            global_val_ir += this->get_init()->print();
        } catch (...) {
            global_val_ir += "zeroinitializer";
        }
    } else {
        global_val_ir += "zeroinitializer";
    }
    
    return global_val_ir;
}