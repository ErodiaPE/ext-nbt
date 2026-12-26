PHP_ARG_ENABLE(nbt, whether to enable nbt support,
[  --enable-nbt          Enable nbt support])

if test "$PHP_NBT" != "no"; then
  PHP_REQUIRE_CXX()
  PHP_SUBST(NBT_SHARED_LIBADD)
  AC_DEFINE(HAVE_NBT, 1, [Have nbt support])
  PHP_NEW_EXTENSION(nbt, nbt.cpp, $ext_shared,, -std=c++17 -fno-strict-aliasing, yes)
fi
