# ext-nbt

Native C++ NBT encoder and decoder for PocketMine-MP (`LittleEndian`, `Network` VarInt/ZigZag, and `BigEndian`).

- `nbt_read()` / `nbt_read_multiple()` / `nbt_read_headless()` construct `pocketmine\nbt\TreeRoot` and `pocketmine\nbt\tag\*` objects directly in C++.
- `nbt_write()` / `nbt_write_multiple()` / `nbt_write_headless()` serialize `TreeRoot` / `Tag` trees directly from Zend object properties in C++.

PocketMine-MP (ErodiaPE fork) uses the extension when loaded and falls back to PHP otherwise.

## Build

Linux, with the `phpize` of the PHP version that runs the server (thread-safe build):

```
phpize && ./configure && make && make test && make install
```

Then add `extension=nbt` to `php.ini`. On Windows, place this folder in `ext/` of the PHP sources and configure with `--enable-nbt=shared`.

## License

LGPL-3.0, matching PocketMine-MP.
