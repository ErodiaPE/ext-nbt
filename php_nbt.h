#ifndef PHP_NBT_H
#define PHP_NBT_H

#ifdef __cplusplus
extern "C" {
#endif
#include "php.h"

#define PHP_NBT_VERSION "0.1.1"

extern zend_module_entry nbt_module_entry;
#define phpext_nbt_ptr &nbt_module_entry
#ifdef __cplusplus
}
#endif

#endif
