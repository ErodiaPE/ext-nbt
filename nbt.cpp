// Native C++ NBT encoder and decoder for PocketMine-MP (LittleEndian, Network/VarInt, BigEndian).
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

extern "C" {
#include "php.h"
#include "ext/spl/spl_exceptions.h"
#include "ext/standard/info.h"
#include "zend_exceptions.h"
}
#include "php_nbt.h"

#undef min
#undef max

namespace {

constexpr zend_long FORMAT_LITTLE_ENDIAN = 0;
constexpr zend_long FORMAT_NETWORK = 1;
constexpr zend_long FORMAT_BIG_ENDIAN = 2;

constexpr uint8_t TAG_END = 0;
constexpr uint8_t TAG_BYTE = 1;
constexpr uint8_t TAG_SHORT = 2;
constexpr uint8_t TAG_INT = 3;
constexpr uint8_t TAG_LONG = 4;
constexpr uint8_t TAG_FLOAT = 5;
constexpr uint8_t TAG_DOUBLE = 6;
constexpr uint8_t TAG_BYTE_ARRAY = 7;
constexpr uint8_t TAG_STRING = 8;
constexpr uint8_t TAG_LIST = 9;
constexpr uint8_t TAG_COMPOUND = 10;
constexpr uint8_t TAG_INT_ARRAY = 11;

constexpr size_t MAX_STRING_LEN = 32767;
constexpr zend_long MAX_HARD_READ_DEPTH = 512;
constexpr uint32_t MAX_INITIAL_ARRAY_ALLOC = 1024;
constexpr int MAX_WRITE_DEPTH = 512;

struct NbtDataError : public std::runtime_error {
	using std::runtime_error::runtime_error;
};

struct NbtInvalidArgError : public std::invalid_argument {
	using std::invalid_argument::invalid_argument;
};

struct ZvalGuard {
	zval zv;
	bool active = false;

	ZvalGuard() { ZVAL_UNDEF(&zv); }
	~ZvalGuard() {
		if (active) {
			zval_ptr_dtor(&zv);
		}
	}
	void arm() { active = true; }
	zval release() {
		active = false;
		zval out = zv;
		ZVAL_UNDEF(&zv);
		return out;
	}
};

struct HashGuard {
	HashTable *ht = nullptr;
	explicit HashGuard(HashTable *h) : ht(h) {}
	~HashGuard() {
		if (ht != nullptr) {
			zend_array_destroy(ht);
		}
	}
	HashTable *release() {
		HashTable *out = ht;
		ht = nullptr;
		return out;
	}
};

struct NbtClasses {
	zend_class_entry *treeRootCe;
	zend_class_entry *nbtDataExceptionCe;
	zend_class_entry *tagCe;
	zend_class_entry *byteCe;
	zend_class_entry *shortCe;
	zend_class_entry *intCe;
	zend_class_entry *longCe;
	zend_class_entry *floatCe;
	zend_class_entry *doubleCe;
	zend_class_entry *byteArrayCe;
	zend_class_entry *stringCe;
	zend_class_entry *listCe;
	zend_class_entry *compoundCe;
	zend_class_entry *intArrayCe;

	uint32_t treeRootRootOff;
	uint32_t treeRootNameOff;
	uint32_t byteValueOff;
	uint32_t shortValueOff;
	uint32_t intValueOff;
	uint32_t longValueOff;
	uint32_t floatValueOff;
	uint32_t doubleValueOff;
	uint32_t byteArrayValueOff;
	uint32_t stringValueOff;
	uint32_t listTagTypeOff;
	uint32_t listValueOff;
	uint32_t compoundValueOff;
	uint32_t intArrayValueOff;
};

ZEND_TLS NbtClasses *nbtClasses = nullptr;

zend_class_entry *lookupClass(const char *name, size_t len) {
	zend_string *zname = zend_string_init(name, len, 0);
	zend_class_entry *ce = zend_lookup_class(zname);
	zend_string_release(zname);
	if (ce == nullptr) {
		throw std::runtime_error(std::string("Required class not found: ") + std::string(name, len));
	}
	return ce;
}

uint32_t lookupPropOffset(zend_class_entry *ce, const char *propName, size_t len) {
	auto *info = static_cast<zend_property_info *>(zend_hash_str_find_ptr(&ce->properties_info, propName, len));
	if (info == nullptr || (info->flags & ZEND_ACC_STATIC)) {
		throw std::runtime_error(std::string("Property not found: ") + ZSTR_VAL(ce->name) + "::$" + std::string(propName, len));
	}
	return info->offset;
}

const NbtClasses &getClasses() {
	if (nbtClasses != nullptr) {
		return *nbtClasses;
	}
	auto *c = new NbtClasses();
	try {
		c->treeRootCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\TreeRoot"));
		c->nbtDataExceptionCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\NbtDataException"));
		c->tagCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\Tag"));
		c->byteCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\ByteTag"));
		c->shortCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\ShortTag"));
		c->intCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\IntTag"));
		c->longCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\LongTag"));
		c->floatCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\FloatTag"));
		c->doubleCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\DoubleTag"));
		c->byteArrayCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\ByteArrayTag"));
		c->stringCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\StringTag"));
		c->listCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\ListTag"));
		c->compoundCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\CompoundTag"));
		c->intArrayCe = lookupClass(ZEND_STRL("pocketmine\\nbt\\tag\\IntArrayTag"));

		c->treeRootRootOff = lookupPropOffset(c->treeRootCe, ZEND_STRL("root"));
		c->treeRootNameOff = lookupPropOffset(c->treeRootCe, ZEND_STRL("name"));
		c->byteValueOff = lookupPropOffset(c->byteCe, ZEND_STRL("value"));
		c->shortValueOff = lookupPropOffset(c->shortCe, ZEND_STRL("value"));
		c->intValueOff = lookupPropOffset(c->intCe, ZEND_STRL("value"));
		c->longValueOff = lookupPropOffset(c->longCe, ZEND_STRL("value"));
		c->floatValueOff = lookupPropOffset(c->floatCe, ZEND_STRL("value"));
		c->doubleValueOff = lookupPropOffset(c->doubleCe, ZEND_STRL("value"));
		c->byteArrayValueOff = lookupPropOffset(c->byteArrayCe, ZEND_STRL("value"));
		c->stringValueOff = lookupPropOffset(c->stringCe, ZEND_STRL("value"));
		c->listTagTypeOff = lookupPropOffset(c->listCe, ZEND_STRL("tagType"));
		c->listValueOff = lookupPropOffset(c->listCe, ZEND_STRL("value"));
		c->compoundValueOff = lookupPropOffset(c->compoundCe, ZEND_STRL("value"));
		c->intArrayValueOff = lookupPropOffset(c->intArrayCe, ZEND_STRL("value"));
	} catch (...) {
		delete c;
		throw;
	}
	nbtClasses = c;
	return *nbtClasses;
}

inline uint16_t readU16LE(const uint8_t *p) {
	return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
inline uint16_t readU16BE(const uint8_t *p) {
	return (static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]);
}
inline uint32_t readU32LE(const uint8_t *p) {
	return static_cast<uint32_t>(p[0]) |
		(static_cast<uint32_t>(p[1]) << 8) |
		(static_cast<uint32_t>(p[2]) << 16) |
		(static_cast<uint32_t>(p[3]) << 24);
}
inline uint32_t readU32BE(const uint8_t *p) {
	return (static_cast<uint32_t>(p[0]) << 24) |
		(static_cast<uint32_t>(p[1]) << 16) |
		(static_cast<uint32_t>(p[2]) << 8) |
		static_cast<uint32_t>(p[3]);
}
inline uint64_t readU64LE(const uint8_t *p) {
	return static_cast<uint64_t>(readU32LE(p)) | (static_cast<uint64_t>(readU32LE(p + 4)) << 32);
}
inline uint64_t readU64BE(const uint8_t *p) {
	return (static_cast<uint64_t>(readU32BE(p)) << 32) | static_cast<uint64_t>(readU32BE(p + 4));
}

inline void writeU16LE(std::string &out, uint16_t v) {
	char b[2] = { static_cast<char>(v & 0xff), static_cast<char>((v >> 8) & 0xff) };
	out.append(b, 2);
}
inline void writeU16BE(std::string &out, uint16_t v) {
	char b[2] = { static_cast<char>((v >> 8) & 0xff), static_cast<char>(v & 0xff) };
	out.append(b, 2);
}
inline void writeU32LE(std::string &out, uint32_t v) {
	char b[4] = {
		static_cast<char>(v & 0xff),
		static_cast<char>((v >> 8) & 0xff),
		static_cast<char>((v >> 16) & 0xff),
		static_cast<char>((v >> 24) & 0xff)
	};
	out.append(b, 4);
}
inline void writeU32BE(std::string &out, uint32_t v) {
	char b[4] = {
		static_cast<char>((v >> 24) & 0xff),
		static_cast<char>((v >> 16) & 0xff),
		static_cast<char>((v >> 8) & 0xff),
		static_cast<char>(v & 0xff)
	};
	out.append(b, 4);
}
inline void writeU64LE(std::string &out, uint64_t v) {
	writeU32LE(out, static_cast<uint32_t>(v & 0xffffffffu));
	writeU32LE(out, static_cast<uint32_t>(v >> 32));
}
inline void writeU64BE(std::string &out, uint64_t v) {
	writeU32BE(out, static_cast<uint32_t>(v >> 32));
	writeU32BE(out, static_cast<uint32_t>(v & 0xffffffffu));
}

inline void writeUVarInt32(std::string &out, uint32_t v) {
	char b[5];
	size_t n = 0;
	while (v >= 0x80u) {
		b[n++] = static_cast<char>((v & 0x7fu) | 0x80u);
		v >>= 7;
	}
	b[n++] = static_cast<char>(v);
	out.append(b, n);
}

inline void writeUVarLong64(std::string &out, uint64_t v) {
	char b[10];
	size_t n = 0;
	while (v >= 0x80ull) {
		b[n++] = static_cast<char>((v & 0x7full) | 0x80ull);
		v >>= 7;
	}
	b[n++] = static_cast<char>(v);
	out.append(b, n);
}

class Reader {
public:
	const uint8_t *data;
	size_t len;
	size_t pos;
	zend_long format;
	zend_long maxDepth;
	zend_long currentDepth = 0;
	const NbtClasses &cls;

	Reader(const char *buf, size_t length, size_t offset, zend_long fmt, zend_long maxD, const NbtClasses &c) :
		data(reinterpret_cast<const uint8_t *>(buf)), len(length), pos(offset), format(fmt), maxDepth(maxD), cls(c) {}

	void need(size_t n) const {
		if (n > len - pos) {
			throw NbtDataError("Not enough bytes left in buffer");
		}
	}

	uint8_t readByte() {
		need(1);
		return data[pos++];
	}

	int8_t readSignedByte() {
		return static_cast<int8_t>(readByte());
	}

	uint16_t readUShort() {
		need(2);
		uint16_t v = (format == FORMAT_BIG_ENDIAN) ? readU16BE(data + pos) : readU16LE(data + pos);
		pos += 2;
		return v;
	}

	int16_t readSignedShort() {
		return static_cast<int16_t>(readUShort());
	}

	uint32_t readUVarInt32() {
		uint32_t val = 0;
		for (unsigned shift = 0; shift < 35; shift += 7) {
			if (pos >= len) {
				throw NbtDataError("No bytes left in buffer");
			}
			const uint8_t b = data[pos++];
			val |= static_cast<uint32_t>(b & 0x7fu) << shift;
			if ((b & 0x80u) == 0) {
				return val;
			}
		}
		throw NbtDataError("VarInt did not terminate after 5 bytes!");
	}

	int32_t readInt() {
		if (format == FORMAT_NETWORK) {
			const uint32_t raw = readUVarInt32();
			return static_cast<int32_t>((raw >> 1) ^ (~(raw & 1u) + 1u));
		}
		need(4);
		uint32_t v = (format == FORMAT_BIG_ENDIAN) ? readU32BE(data + pos) : readU32LE(data + pos);
		pos += 4;
		return static_cast<int32_t>(v);
	}

	int64_t readLong() {
		if (format == FORMAT_NETWORK) {
			uint64_t raw = 0;
			bool terminated = false;
			for (unsigned shift = 0; shift < 70; shift += 7) {
				if (pos >= len) {
					throw NbtDataError("No bytes left in buffer");
				}
				const uint8_t b = data[pos++];
				raw |= static_cast<uint64_t>(b & 0x7full) << shift;
				if ((b & 0x80u) == 0) {
					terminated = true;
					break;
				}
			}
			if (!terminated) {
				throw NbtDataError("VarLong did not terminate after 10 bytes!");
			}
			return static_cast<int64_t>((raw >> 1) ^ (~(raw & 1ull) + 1ull));
		}
		need(8);
		uint64_t v = (format == FORMAT_BIG_ENDIAN) ? readU64BE(data + pos) : readU64LE(data + pos);
		pos += 8;
		return static_cast<int64_t>(v);
	}

	double readFloat() {
		need(4);
		uint32_t bits = (format == FORMAT_BIG_ENDIAN) ? readU32BE(data + pos) : readU32LE(data + pos);
		pos += 4;
		float f;
		std::memcpy(&f, &bits, sizeof(float));
		return static_cast<double>(f);
	}

	double readDouble() {
		need(8);
		uint64_t bits = (format == FORMAT_BIG_ENDIAN) ? readU64BE(data + pos) : readU64LE(data + pos);
		pos += 8;
		double d;
		std::memcpy(&d, &bits, sizeof(double));
		return d;
	}

	void readStringSlice(const char *&ptr, size_t &slen) {
		uint32_t s = (format == FORMAT_NETWORK) ? readUVarInt32() : static_cast<uint32_t>(readUShort());
		if (s > MAX_STRING_LEN) {
			throw NbtDataError("NBT string length too large (" + std::to_string(s) + " > 32767)");
		}
		need(s);
		ptr = reinterpret_cast<const char *>(data + pos);
		slen = s;
		pos += s;
	}

	zval readTag(uint8_t type) {
		ZvalGuard guard;
		switch (type) {
			case TAG_BYTE: {
				int8_t v = readSignedByte();
				object_init_ex(&guard.zv, cls.byteCe);
				guard.arm();
				ZVAL_LONG(OBJ_PROP(Z_OBJ(guard.zv), cls.byteValueOff), static_cast<zend_long>(v));
				return guard.release();
			}
			case TAG_SHORT: {
				int16_t v = readSignedShort();
				object_init_ex(&guard.zv, cls.shortCe);
				guard.arm();
				ZVAL_LONG(OBJ_PROP(Z_OBJ(guard.zv), cls.shortValueOff), static_cast<zend_long>(v));
				return guard.release();
			}
			case TAG_INT: {
				int32_t v = readInt();
				object_init_ex(&guard.zv, cls.intCe);
				guard.arm();
				ZVAL_LONG(OBJ_PROP(Z_OBJ(guard.zv), cls.intValueOff), static_cast<zend_long>(v));
				return guard.release();
			}
			case TAG_LONG: {
				int64_t v = readLong();
				object_init_ex(&guard.zv, cls.longCe);
				guard.arm();
				ZVAL_LONG(OBJ_PROP(Z_OBJ(guard.zv), cls.longValueOff), static_cast<zend_long>(v));
				return guard.release();
			}
			case TAG_FLOAT: {
				double v = readFloat();
				object_init_ex(&guard.zv, cls.floatCe);
				guard.arm();
				ZVAL_DOUBLE(OBJ_PROP(Z_OBJ(guard.zv), cls.floatValueOff), v);
				return guard.release();
			}
			case TAG_DOUBLE: {
				double v = readDouble();
				object_init_ex(&guard.zv, cls.doubleCe);
				guard.arm();
				ZVAL_DOUBLE(OBJ_PROP(Z_OBJ(guard.zv), cls.doubleValueOff), v);
				return guard.release();
			}
			case TAG_BYTE_ARRAY: {
				int32_t count = readInt();
				if (count < 0) {
					throw NbtDataError("Array length cannot be less than zero (" + std::to_string(count) + " < 0)");
				}
				const size_t ucount = static_cast<size_t>(count);
				need(ucount);
				const char *ptr = reinterpret_cast<const char *>(data + pos);
				pos += ucount;
				object_init_ex(&guard.zv, cls.byteArrayCe);
				guard.arm();
				ZVAL_STRINGL(OBJ_PROP(Z_OBJ(guard.zv), cls.byteArrayValueOff), ptr, ucount);
				return guard.release();
			}
			case TAG_STRING: {
				const char *ptr;
				size_t slen;
				readStringSlice(ptr, slen);
				object_init_ex(&guard.zv, cls.stringCe);
				guard.arm();
				ZVAL_STRINGL(OBJ_PROP(Z_OBJ(guard.zv), cls.stringValueOff), ptr, slen);
				return guard.release();
			}
			case TAG_LIST: {
				const uint8_t tagType = readByte();
				const int32_t size = readInt();
				if (size > 0) {
					if (tagType == TAG_END) {
						throw NbtDataError("Unexpected non-empty list of TAG_End");
					}
					if (tagType > TAG_INT_ARRAY) {
						throw NbtDataError("Unknown NBT tag type " + std::to_string(tagType));
					}
					// Every NBT element consumes at least 1 byte; validate before allocating to prevent OOM DoS.
					need(static_cast<size_t>(size));
					const zend_long effectiveMaxDepth = (maxDepth > 0 && maxDepth < MAX_HARD_READ_DEPTH) ? maxDepth : MAX_HARD_READ_DEPTH;
					if (++currentDepth > effectiveMaxDepth) {
						--currentDepth;
						throw NbtDataError("Nesting level too deep: reached max depth of " + std::to_string(effectiveMaxDepth) + " tags");
					}
					HashGuard hguard(zend_new_array(std::min<uint32_t>(static_cast<uint32_t>(size), MAX_INITIAL_ARRAY_ALLOC)));
					try {
						zend_hash_real_init_packed(hguard.ht);
						for (int32_t i = 0; i < size; ++i) {
							zval elem = readTag(tagType);
							zend_hash_next_index_insert_new(hguard.ht, &elem);
						}
					} catch (...) {
						--currentDepth;
						throw;
					}
					--currentDepth;
					object_init_ex(&guard.zv, cls.listCe);
					guard.arm();
					ZVAL_LONG(OBJ_PROP(Z_OBJ(guard.zv), cls.listTagTypeOff), static_cast<zend_long>(tagType));
					zval *valProp = OBJ_PROP(Z_OBJ(guard.zv), cls.listValueOff);
					zval_ptr_dtor(valProp);
					ZVAL_ARR(valProp, hguard.release());
					return guard.release();
				}
				object_init_ex(&guard.zv, cls.listCe);
				guard.arm();
				ZVAL_LONG(OBJ_PROP(Z_OBJ(guard.zv), cls.listTagTypeOff), static_cast<zend_long>(tagType));
				zval *valProp = OBJ_PROP(Z_OBJ(guard.zv), cls.listValueOff);
				zval_ptr_dtor(valProp);
				ZVAL_ARR(valProp, zend_new_array(0));
				return guard.release();
			}
			case TAG_COMPOUND: {
				const zend_long effectiveMaxDepth = (maxDepth > 0 && maxDepth < MAX_HARD_READ_DEPTH) ? maxDepth : MAX_HARD_READ_DEPTH;
				if (++currentDepth > effectiveMaxDepth) {
					--currentDepth;
					throw NbtDataError("Nesting level too deep: reached max depth of " + std::to_string(effectiveMaxDepth) + " tags");
				}
				HashGuard hguard(zend_new_array(8));
				try {
					for (;;) {
						const uint8_t childType = readByte();
						if (childType == TAG_END) {
							break;
						}
						const char *kptr;
						size_t klen;
						readStringSlice(kptr, klen);
						zval child = readTag(childType);
						zend_string *zkey = zend_string_init(kptr, klen, 0);
						zend_ulong hval;
						zval *added = ZEND_HANDLE_NUMERIC(zkey, hval) ?
							zend_hash_index_add(hguard.ht, hval, &child) :
							zend_hash_add(hguard.ht, zkey, &child);
						if (added == nullptr) {
							// Keep first tag on duplicate key, matching CompoundTag::read().
							zval_ptr_dtor(&child);
						}
						zend_string_release(zkey);
					}
				} catch (...) {
					--currentDepth;
					throw;
				}
				--currentDepth;
				object_init_ex(&guard.zv, cls.compoundCe);
				guard.arm();
				zval *valProp = OBJ_PROP(Z_OBJ(guard.zv), cls.compoundValueOff);
				zval_ptr_dtor(valProp);
				ZVAL_ARR(valProp, hguard.release());
				return guard.release();
			}
			case TAG_INT_ARRAY: {
				const int32_t count = readInt();
				if (count < 0) {
					throw NbtDataError("Array length cannot be less than zero (" + std::to_string(count) + " < 0)");
				}
				const size_t ucount = static_cast<size_t>(count);
				// Validate buffer has enough bytes (at least 1B per VarInt in Network, 4B per int in LE/BE) before allocating.
				if (format == FORMAT_NETWORK) {
					need(ucount);
				} else if (ucount > (len - pos) / 4) {
					throw NbtDataError("Not enough bytes left in buffer");
				}
				HashGuard hguard(zend_new_array(std::min<uint32_t>(static_cast<uint32_t>(count), MAX_INITIAL_ARRAY_ALLOC)));
				zend_hash_real_init_packed(hguard.ht);
				for (int32_t i = 0; i < count; ++i) {
					zval elem;
					ZVAL_LONG(&elem, static_cast<zend_long>(readInt()));
					zend_hash_next_index_insert_new(hguard.ht, &elem);
				}
				object_init_ex(&guard.zv, cls.intArrayCe);
				guard.arm();
				zval *valProp = OBJ_PROP(Z_OBJ(guard.zv), cls.intArrayValueOff);
				zval_ptr_dtor(valProp);
				ZVAL_ARR(valProp, hguard.release());
				return guard.release();
			}
			default:
				throw NbtDataError("Unknown NBT tag type " + std::to_string(type));
		}
	}

	zval readRoot() {
		const uint8_t type = readByte();
		if (type == TAG_END) {
			throw NbtDataError("Found TAG_End at the start of buffer");
		}
		const char *namePtr;
		size_t nameLen;
		readStringSlice(namePtr, nameLen);
		ZvalGuard tagGuard;
		tagGuard.zv = readTag(type);
		tagGuard.arm();

		ZvalGuard rootGuard;
		object_init_ex(&rootGuard.zv, cls.treeRootCe);
		rootGuard.arm();
		zval *rootProp = OBJ_PROP(Z_OBJ(rootGuard.zv), cls.treeRootRootOff);
		*rootProp = tagGuard.release();
		ZVAL_STRINGL(OBJ_PROP(Z_OBJ(rootGuard.zv), cls.treeRootNameOff), namePtr, nameLen);
		return rootGuard.release();
	}
};

class Writer {
public:
	std::string out;
	zend_long format;
	const NbtClasses &cls;

	Writer(zend_long fmt, const NbtClasses &c) : format(fmt), cls(c) {
		out.reserve(128);
	}

	void writeByte(uint8_t v) {
		out.push_back(static_cast<char>(v));
	}

	void writeShort(uint16_t v) {
		if (format == FORMAT_BIG_ENDIAN) {
			writeU16BE(out, v);
		} else {
			writeU16LE(out, v);
		}
	}

	void writeInt(int32_t v) {
		if (format == FORMAT_NETWORK) {
			const uint32_t zz = (static_cast<uint32_t>(v) << 1) ^ static_cast<uint32_t>(v >> 31);
			writeUVarInt32(out, zz);
		} else if (format == FORMAT_BIG_ENDIAN) {
			writeU32BE(out, static_cast<uint32_t>(v));
		} else {
			writeU32LE(out, static_cast<uint32_t>(v));
		}
	}

	void writeLong(int64_t v) {
		if (format == FORMAT_NETWORK) {
			const uint64_t zz = (static_cast<uint64_t>(v) << 1) ^ static_cast<uint64_t>(v >> 63);
			writeUVarLong64(out, zz);
		} else if (format == FORMAT_BIG_ENDIAN) {
			writeU64BE(out, static_cast<uint64_t>(v));
		} else {
			writeU64LE(out, static_cast<uint64_t>(v));
		}
	}

	void writeFloat(double d) {
		float f = static_cast<float>(d);
		uint32_t bits;
		std::memcpy(&bits, &f, sizeof(float));
		if (format == FORMAT_BIG_ENDIAN) {
			writeU32BE(out, bits);
		} else {
			writeU32LE(out, bits);
		}
	}

	void writeDouble(double d) {
		uint64_t bits;
		std::memcpy(&bits, &d, sizeof(double));
		if (format == FORMAT_BIG_ENDIAN) {
			writeU64BE(out, bits);
		} else {
			writeU64LE(out, bits);
		}
	}

	void writeString(const char *ptr, size_t slen) {
		if (slen > MAX_STRING_LEN) {
			throw NbtInvalidArgError("NBT string length too large (" + std::to_string(slen) + " > 32767)");
		}
		if (format == FORMAT_NETWORK) {
			writeUVarInt32(out, static_cast<uint32_t>(slen));
		} else {
			writeShort(static_cast<uint16_t>(slen));
		}
		out.append(ptr, slen);
	}

	uint8_t getTagType(zend_class_entry *ce) const {
		if (ce == cls.compoundCe) return TAG_COMPOUND;
		if (ce == cls.stringCe) return TAG_STRING;
		if (ce == cls.intCe) return TAG_INT;
		if (ce == cls.byteCe) return TAG_BYTE;
		if (ce == cls.shortCe) return TAG_SHORT;
		if (ce == cls.listCe) return TAG_LIST;
		if (ce == cls.floatCe) return TAG_FLOAT;
		if (ce == cls.doubleCe) return TAG_DOUBLE;
		if (ce == cls.longCe) return TAG_LONG;
		if (ce == cls.byteArrayCe) return TAG_BYTE_ARRAY;
		if (ce == cls.intArrayCe) return TAG_INT_ARRAY;
		throw NbtInvalidArgError(std::string("Unsupported NBT tag class: ") + ZSTR_VAL(ce->name));
	}

	void writeTagPayload(zend_object *obj, uint8_t type, int depth) {
		if (depth > MAX_WRITE_DEPTH) {
			throw std::runtime_error("Recursive NBT tag dependency detected");
		}
		switch (type) {
			case TAG_BYTE: {
				zval *p = OBJ_PROP(obj, cls.byteValueOff);
				ZVAL_DEREF(p);
				if (Z_TYPE_P(p) != IS_LONG) {
					throw NbtInvalidArgError("ByteTag value must be an int");
				}
				writeByte(static_cast<uint8_t>(Z_LVAL_P(p)));
				return;
			}
			case TAG_SHORT: {
				zval *p = OBJ_PROP(obj, cls.shortValueOff);
				ZVAL_DEREF(p);
				if (Z_TYPE_P(p) != IS_LONG) {
					throw NbtInvalidArgError("ShortTag value must be an int");
				}
				writeShort(static_cast<uint16_t>(Z_LVAL_P(p)));
				return;
			}
			case TAG_INT: {
				zval *p = OBJ_PROP(obj, cls.intValueOff);
				ZVAL_DEREF(p);
				if (Z_TYPE_P(p) != IS_LONG) {
					throw NbtInvalidArgError("IntTag value must be an int");
				}
				writeInt(static_cast<int32_t>(Z_LVAL_P(p)));
				return;
			}
			case TAG_LONG: {
				zval *p = OBJ_PROP(obj, cls.longValueOff);
				ZVAL_DEREF(p);
				if (Z_TYPE_P(p) != IS_LONG) {
					throw NbtInvalidArgError("LongTag value must be an int");
				}
				writeLong(static_cast<int64_t>(Z_LVAL_P(p)));
				return;
			}
			case TAG_FLOAT: {
				zval *p = OBJ_PROP(obj, cls.floatValueOff);
				ZVAL_DEREF(p);
				if (Z_TYPE_P(p) == IS_DOUBLE) {
					writeFloat(Z_DVAL_P(p));
				} else if (Z_TYPE_P(p) == IS_LONG) {
					writeFloat(static_cast<double>(Z_LVAL_P(p)));
				} else {
					throw NbtInvalidArgError("FloatTag value must be a float");
				}
				return;
			}
			case TAG_DOUBLE: {
				zval *p = OBJ_PROP(obj, cls.doubleValueOff);
				ZVAL_DEREF(p);
				if (Z_TYPE_P(p) == IS_DOUBLE) {
					writeDouble(Z_DVAL_P(p));
				} else if (Z_TYPE_P(p) == IS_LONG) {
					writeDouble(static_cast<double>(Z_LVAL_P(p)));
				} else {
					throw NbtInvalidArgError("DoubleTag value must be a float");
				}
				return;
			}
			case TAG_BYTE_ARRAY: {
				zval *p = OBJ_PROP(obj, cls.byteArrayValueOff);
				ZVAL_DEREF(p);
				if (Z_TYPE_P(p) != IS_STRING) {
					throw NbtInvalidArgError("ByteArrayTag value must be a string");
				}
				zend_string *s = Z_STR_P(p);
				if (ZSTR_LEN(s) > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
					throw NbtInvalidArgError("ByteArrayTag length exceeds maximum 32-bit signed int");
				}
				writeInt(static_cast<int32_t>(ZSTR_LEN(s)));
				out.append(ZSTR_VAL(s), ZSTR_LEN(s));
				return;
			}
			case TAG_STRING: {
				zval *p = OBJ_PROP(obj, cls.stringValueOff);
				ZVAL_DEREF(p);
				if (Z_TYPE_P(p) != IS_STRING) {
					throw NbtInvalidArgError("StringTag value must be a string");
				}
				zend_string *s = Z_STR_P(p);
				writeString(ZSTR_VAL(s), ZSTR_LEN(s));
				return;
			}
			case TAG_LIST: {
				zval *tp = OBJ_PROP(obj, cls.listTagTypeOff);
				ZVAL_DEREF(tp);
				zval *vp = OBJ_PROP(obj, cls.listValueOff);
				ZVAL_DEREF(vp);
				if (Z_TYPE_P(tp) != IS_LONG || Z_TYPE_P(vp) != IS_ARRAY) {
					throw NbtInvalidArgError("ListTag properties are not initialised");
				}
				HashTable *ht = Z_ARRVAL_P(vp);
				const uint8_t elemType = static_cast<uint8_t>(Z_LVAL_P(tp));
				writeByte(elemType);
				writeInt(static_cast<int32_t>(zend_hash_num_elements(ht)));
				zval *elem;
				ZEND_HASH_FOREACH_VAL(ht, elem) {
					ZVAL_DEREF(elem);
					if (Z_TYPE_P(elem) != IS_OBJECT) {
						throw NbtInvalidArgError("ListTag element must be a Tag object");
					}
					const uint8_t actualType = getTagType(Z_OBJCE_P(elem));
					if (actualType != elemType) {
						throw NbtInvalidArgError("ListTag element type does not match list tagType");
					}
					writeTagPayload(Z_OBJ_P(elem), actualType, depth + 1);
				} ZEND_HASH_FOREACH_END();
				return;
			}
			case TAG_COMPOUND: {
				zval *vp = OBJ_PROP(obj, cls.compoundValueOff);
				ZVAL_DEREF(vp);
				if (Z_TYPE_P(vp) != IS_ARRAY) {
					throw NbtInvalidArgError("CompoundTag value must be an array");
				}
				HashTable *ht = Z_ARRVAL_P(vp);
				zend_ulong idx;
				zend_string *key;
				zval *val;
				ZEND_HASH_FOREACH_KEY_VAL(ht, idx, key, val) {
					ZVAL_DEREF(val);
					if (Z_TYPE_P(val) != IS_OBJECT) {
						throw NbtInvalidArgError("CompoundTag child must be a Tag object");
					}
					const uint8_t childType = getTagType(Z_OBJCE_P(val));
					writeByte(childType);
					if (key != nullptr) {
						writeString(ZSTR_VAL(key), ZSTR_LEN(key));
					} else {
						std::string numKey = std::to_string(static_cast<zend_long>(idx));
						writeString(numKey.data(), numKey.size());
					}
					writeTagPayload(Z_OBJ_P(val), childType, depth + 1);
				} ZEND_HASH_FOREACH_END();
				writeByte(TAG_END);
				return;
			}
			case TAG_INT_ARRAY: {
				zval *vp = OBJ_PROP(obj, cls.intArrayValueOff);
				ZVAL_DEREF(vp);
				if (Z_TYPE_P(vp) != IS_ARRAY) {
					throw NbtInvalidArgError("IntArrayTag value must be an array");
				}
				HashTable *ht = Z_ARRVAL_P(vp);
				writeInt(static_cast<int32_t>(zend_hash_num_elements(ht)));
				zval *elem;
				ZEND_HASH_FOREACH_VAL(ht, elem) {
					ZVAL_DEREF(elem);
					if (Z_TYPE_P(elem) != IS_LONG) {
						throw NbtInvalidArgError("IntArrayTag elements must be ints");
					}
					writeInt(static_cast<int32_t>(Z_LVAL_P(elem)));
				} ZEND_HASH_FOREACH_END();
				return;
			}
		}
	}

	void writeRoot(zend_object *rootObj) {
		zval *tagZv = OBJ_PROP(rootObj, cls.treeRootRootOff);
		ZVAL_DEREF(tagZv);
		zval *nameZv = OBJ_PROP(rootObj, cls.treeRootNameOff);
		ZVAL_DEREF(nameZv);
		if (Z_TYPE_P(tagZv) != IS_OBJECT || Z_TYPE_P(nameZv) != IS_STRING) {
			throw NbtInvalidArgError("Invalid TreeRoot object");
		}
		const uint8_t type = getTagType(Z_OBJCE_P(tagZv));
		writeByte(type);
		zend_string *name = Z_STR_P(nameZv);
		writeString(ZSTR_VAL(name), ZSTR_LEN(name));
		writeTagPayload(Z_OBJ_P(tagZv), type, 0);
	}
};

} // namespace

ZEND_BEGIN_ARG_WITH_RETURN_OBJ_INFO_EX(arginfo_nbt_read, 0, 1, pocketmine\\nbt\\TreeRoot, 0)
	ZEND_ARG_TYPE_INFO(0, buffer, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, format, IS_LONG, 0, "0")
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(1, offset, IS_LONG, 0, "0")
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, maxDepth, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()

PHP_FUNCTION(nbt_read) {
	zend_string *buffer;
	zend_long format = FORMAT_LITTLE_ENDIAN;
	zval *offsetZv = nullptr;
	zend_long maxDepth = 0;

	ZEND_PARSE_PARAMETERS_START(1, 4)
		Z_PARAM_STR(buffer)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(format)
		Z_PARAM_ZVAL(offsetZv)
		Z_PARAM_LONG(maxDepth)
	ZEND_PARSE_PARAMETERS_END();

	if (format < FORMAT_LITTLE_ENDIAN || format > FORMAT_BIG_ENDIAN) {
		zend_argument_value_error(2, "must be a valid NBT_FORMAT_* constant");
		RETURN_THROWS();
	}
	zend_long offset = 0;
	if (offsetZv != nullptr) {
		zval *tmp = offsetZv;
		ZVAL_DEREF(tmp);
		offset = zval_get_long(tmp);
		if (UNEXPECTED(EG(exception))) {
			RETURN_THROWS();
		}
	}
	if (offset < 0 || static_cast<size_t>(offset) > ZSTR_LEN(buffer)) {
		const NbtClasses *cls = nullptr;
		try { cls = &getClasses(); } catch (...) {}
		zend_throw_exception(cls ? cls->nbtDataExceptionCe : zend_ce_exception, "Not enough bytes left in buffer", 0);
		RETURN_THROWS();
	}

	const NbtClasses *cls = nullptr;
	try {
		cls = &getClasses();
		Reader reader(ZSTR_VAL(buffer), ZSTR_LEN(buffer), static_cast<size_t>(offset), format, maxDepth, *cls);
		zval root = reader.readRoot();
		if (offsetZv != nullptr && Z_ISREF_P(offsetZv)) {
			ZEND_TRY_ASSIGN_REF_LONG(offsetZv, static_cast<zend_long>(reader.pos));
		}
		RETURN_ZVAL(&root, 0, 0);
	} catch (const NbtDataError &e) {
		zend_throw_exception(cls ? cls->nbtDataExceptionCe : zend_ce_exception, e.what(), 0);
		RETURN_THROWS();
	} catch (const std::exception &e) {
		zend_throw_error(nullptr, "%s", e.what());
		RETURN_THROWS();
	}
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_nbt_read_multiple, 0, 1, IS_ARRAY, 0)
	ZEND_ARG_TYPE_INFO(0, buffer, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, format, IS_LONG, 0, "0")
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, maxDepth, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()

PHP_FUNCTION(nbt_read_multiple) {
	zend_string *buffer;
	zend_long format = FORMAT_LITTLE_ENDIAN;
	zend_long maxDepth = 0;

	ZEND_PARSE_PARAMETERS_START(1, 3)
		Z_PARAM_STR(buffer)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(format)
		Z_PARAM_LONG(maxDepth)
	ZEND_PARSE_PARAMETERS_END();

	if (format < FORMAT_LITTLE_ENDIAN || format > FORMAT_BIG_ENDIAN) {
		zend_argument_value_error(2, "must be a valid NBT_FORMAT_* constant");
		RETURN_THROWS();
	}

	const NbtClasses *cls = nullptr;
	try {
		cls = &getClasses();
		Reader reader(ZSTR_VAL(buffer), ZSTR_LEN(buffer), 0, format, maxDepth, *cls);
		HashGuard hguard(zend_new_array(4));
		zend_hash_real_init_packed(hguard.ht);
		while (reader.pos < reader.len) {
			zval root = reader.readRoot();
			zend_hash_next_index_insert_new(hguard.ht, &root);
		}
		RETURN_ARR(hguard.release());
	} catch (const NbtDataError &e) {
		zend_throw_exception(cls ? cls->nbtDataExceptionCe : zend_ce_exception, e.what(), 0);
		RETURN_THROWS();
	} catch (const std::exception &e) {
		zend_throw_error(nullptr, "%s", e.what());
		RETURN_THROWS();
	}
}

ZEND_BEGIN_ARG_WITH_RETURN_OBJ_INFO_EX(arginfo_nbt_read_headless, 0, 3, pocketmine\\nbt\\tag\\Tag, 0)
	ZEND_ARG_TYPE_INFO(0, buffer, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO(0, format, IS_LONG, 0)
	ZEND_ARG_TYPE_INFO(0, rootType, IS_LONG, 0)
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(1, offset, IS_LONG, 0, "0")
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, maxDepth, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()

PHP_FUNCTION(nbt_read_headless) {
	zend_string *buffer;
	zend_long format, rootType;
	zval *offsetZv = nullptr;
	zend_long maxDepth = 0;

	ZEND_PARSE_PARAMETERS_START(3, 5)
		Z_PARAM_STR(buffer)
		Z_PARAM_LONG(format)
		Z_PARAM_LONG(rootType)
		Z_PARAM_OPTIONAL
		Z_PARAM_ZVAL(offsetZv)
		Z_PARAM_LONG(maxDepth)
	ZEND_PARSE_PARAMETERS_END();

	if (format < FORMAT_LITTLE_ENDIAN || format > FORMAT_BIG_ENDIAN) {
		zend_argument_value_error(2, "must be a valid NBT_FORMAT_* constant");
		RETURN_THROWS();
	}
	zend_long offset = 0;
	if (offsetZv != nullptr) {
		zval *tmp = offsetZv;
		ZVAL_DEREF(tmp);
		offset = zval_get_long(tmp);
		if (UNEXPECTED(EG(exception))) {
			RETURN_THROWS();
		}
	}
	if (offset < 0 || static_cast<size_t>(offset) > ZSTR_LEN(buffer)) {
		const NbtClasses *cls = nullptr;
		try { cls = &getClasses(); } catch (...) {}
		zend_throw_exception(cls ? cls->nbtDataExceptionCe : zend_ce_exception, "Not enough bytes left in buffer", 0);
		RETURN_THROWS();
	}

	const NbtClasses *cls = nullptr;
	try {
		cls = &getClasses();
		Reader reader(ZSTR_VAL(buffer), ZSTR_LEN(buffer), static_cast<size_t>(offset), format, maxDepth, *cls);
		if (rootType < 0 || rootType > 255) {
			throw NbtDataError("Unknown NBT tag type " + std::to_string(rootType));
		}
		zval tag = reader.readTag(static_cast<uint8_t>(rootType));
		if (offsetZv != nullptr && Z_ISREF_P(offsetZv)) {
			ZEND_TRY_ASSIGN_REF_LONG(offsetZv, static_cast<zend_long>(reader.pos));
		}
		RETURN_ZVAL(&tag, 0, 0);
	} catch (const NbtDataError &e) {
		zend_throw_exception(cls ? cls->nbtDataExceptionCe : zend_ce_exception, e.what(), 0);
		RETURN_THROWS();
	} catch (const std::exception &e) {
		zend_throw_error(nullptr, "%s", e.what());
		RETURN_THROWS();
	}
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_nbt_write, 0, 1, IS_STRING, 0)
	ZEND_ARG_OBJ_INFO(0, root, pocketmine\\nbt\\TreeRoot, 0)
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, format, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()

PHP_FUNCTION(nbt_write) {
	zval *rootZv;
	zend_long format = FORMAT_LITTLE_ENDIAN;

	ZEND_PARSE_PARAMETERS_START(1, 2)
		Z_PARAM_OBJECT(rootZv)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(format)
	ZEND_PARSE_PARAMETERS_END();

	if (format < FORMAT_LITTLE_ENDIAN || format > FORMAT_BIG_ENDIAN) {
		zend_argument_value_error(2, "must be a valid NBT_FORMAT_* constant");
		RETURN_THROWS();
	}

	try {
		const NbtClasses &cls = getClasses();
		if (!instanceof_function(Z_OBJCE_P(rootZv), cls.treeRootCe)) {
			zend_argument_type_error(1, "must be of type pocketmine\\nbt\\TreeRoot");
			RETURN_THROWS();
		}
		Writer writer(format, cls);
		writer.writeRoot(Z_OBJ_P(rootZv));
		RETURN_STRINGL(writer.out.data(), writer.out.size());
	} catch (const NbtInvalidArgError &e) {
		zend_throw_exception(spl_ce_InvalidArgumentException, e.what(), 0);
		RETURN_THROWS();
	} catch (const std::exception &e) {
		zend_throw_error(nullptr, "%s", e.what());
		RETURN_THROWS();
	}
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_nbt_write_multiple, 0, 1, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO(0, roots, IS_ARRAY, 0)
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, format, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()

PHP_FUNCTION(nbt_write_multiple) {
	HashTable *roots;
	zend_long format = FORMAT_LITTLE_ENDIAN;

	ZEND_PARSE_PARAMETERS_START(1, 2)
		Z_PARAM_ARRAY_HT(roots)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(format)
	ZEND_PARSE_PARAMETERS_END();

	if (format < FORMAT_LITTLE_ENDIAN || format > FORMAT_BIG_ENDIAN) {
		zend_argument_value_error(2, "must be a valid NBT_FORMAT_* constant");
		RETURN_THROWS();
	}

	try {
		const NbtClasses &cls = getClasses();
		Writer writer(format, cls);
		zval *rootZv;
		ZEND_HASH_FOREACH_VAL(roots, rootZv) {
			ZVAL_DEREF(rootZv);
			if (Z_TYPE_P(rootZv) != IS_OBJECT || !instanceof_function(Z_OBJCE_P(rootZv), cls.treeRootCe)) {
				zend_argument_type_error(1, "elements must be of type pocketmine\\nbt\\TreeRoot");
				RETURN_THROWS();
			}
			writer.writeRoot(Z_OBJ_P(rootZv));
		} ZEND_HASH_FOREACH_END();
		RETURN_STRINGL(writer.out.data(), writer.out.size());
	} catch (const NbtInvalidArgError &e) {
		zend_throw_exception(spl_ce_InvalidArgumentException, e.what(), 0);
		RETURN_THROWS();
	} catch (const std::exception &e) {
		zend_throw_error(nullptr, "%s", e.what());
		RETURN_THROWS();
	}
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_nbt_write_headless, 0, 1, IS_STRING, 0)
	ZEND_ARG_OBJ_INFO(0, tag, pocketmine\\nbt\\tag\\Tag, 0)
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, format, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()

PHP_FUNCTION(nbt_write_headless) {
	zval *tagZv;
	zend_long format = FORMAT_LITTLE_ENDIAN;

	ZEND_PARSE_PARAMETERS_START(1, 2)
		Z_PARAM_OBJECT(tagZv)
		Z_PARAM_OPTIONAL
		Z_PARAM_LONG(format)
	ZEND_PARSE_PARAMETERS_END();

	if (format < FORMAT_LITTLE_ENDIAN || format > FORMAT_BIG_ENDIAN) {
		zend_argument_value_error(2, "must be a valid NBT_FORMAT_* constant");
		RETURN_THROWS();
	}

	try {
		const NbtClasses &cls = getClasses();
		if (!instanceof_function(Z_OBJCE_P(tagZv), cls.tagCe)) {
			zend_argument_type_error(1, "must be of type pocketmine\\nbt\\tag\\Tag");
			RETURN_THROWS();
		}
		Writer writer(format, cls);
		const uint8_t type = writer.getTagType(Z_OBJCE_P(tagZv));
		writer.writeTagPayload(Z_OBJ_P(tagZv), type, 0);
		RETURN_STRINGL(writer.out.data(), writer.out.size());
	} catch (const NbtInvalidArgError &e) {
		zend_throw_exception(spl_ce_InvalidArgumentException, e.what(), 0);
		RETURN_THROWS();
	} catch (const std::exception &e) {
		zend_throw_error(nullptr, "%s", e.what());
		RETURN_THROWS();
	}
}

static const zend_function_entry nbt_functions[] = {
	PHP_FE(nbt_read, arginfo_nbt_read)
	PHP_FE(nbt_read_multiple, arginfo_nbt_read_multiple)
	PHP_FE(nbt_read_headless, arginfo_nbt_read_headless)
	PHP_FE(nbt_write, arginfo_nbt_write)
	PHP_FE(nbt_write_multiple, arginfo_nbt_write_multiple)
	PHP_FE(nbt_write_headless, arginfo_nbt_write_headless)
	PHP_FE_END
};

PHP_MINIT_FUNCTION(nbt) {
	REGISTER_LONG_CONSTANT("NBT_FORMAT_LITTLE_ENDIAN", FORMAT_LITTLE_ENDIAN, CONST_CS | CONST_PERSISTENT);
	REGISTER_LONG_CONSTANT("NBT_FORMAT_NETWORK", FORMAT_NETWORK, CONST_CS | CONST_PERSISTENT);
	REGISTER_LONG_CONSTANT("NBT_FORMAT_BIG_ENDIAN", FORMAT_BIG_ENDIAN, CONST_CS | CONST_PERSISTENT);
	return SUCCESS;
}

PHP_RSHUTDOWN_FUNCTION(nbt) {
	delete nbtClasses;
	nbtClasses = nullptr;
	return SUCCESS;
}

PHP_MINFO_FUNCTION(nbt) {
	php_info_print_table_start();
	php_info_print_table_row(2, "nbt support", "enabled");
	php_info_print_table_row(2, "Version", PHP_NBT_VERSION);
	php_info_print_table_end();
}

zend_module_entry nbt_module_entry = {
	STANDARD_MODULE_HEADER,
	"nbt",
	nbt_functions,
	PHP_MINIT(nbt),
	nullptr, nullptr, PHP_RSHUTDOWN(nbt),
	PHP_MINFO(nbt),
	PHP_NBT_VERSION,
	STANDARD_MODULE_PROPERTIES
};

#ifdef COMPILE_DL_NBT
extern "C" {
ZEND_GET_MODULE(nbt)
}
#endif
