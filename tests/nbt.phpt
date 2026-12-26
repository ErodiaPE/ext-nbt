--TEST--
nbt_read and nbt_write roundtrip all 11 NBT tag types across LittleEndian, Network, and BigEndian formats
--EXTENSIONS--
nbt
--FILE--
<?php
namespace pocketmine\nbt {
	class NbtDataException extends \RuntimeException {}
	class TreeRoot {
		private $root;
		private $name;
		public function __construct($root, string $name = "") { $this->root = $root; $this->name = $name; }
		public function getTag() { return $this->root; }
		public function getName() : string { return $this->name; }
	}
}
namespace pocketmine\nbt\tag {
	abstract class Tag { protected $cloning = false; }
	final class ByteTag extends Tag { private $value; public function __construct(int $v) { $this->value = $v; } public function getValue() { return $this->value; } }
	final class ShortTag extends Tag { private $value; public function __construct(int $v) { $this->value = $v; } public function getValue() { return $this->value; } }
	final class IntTag extends Tag { private $value; public function __construct(int $v) { $this->value = $v; } public function getValue() { return $this->value; } }
	final class LongTag extends Tag { private $value; public function __construct(int $v) { $this->value = $v; } public function getValue() { return $this->value; } }
	final class FloatTag extends Tag { private $value; public function __construct(float $v) { $this->value = $v; } public function getValue() { return $this->value; } }
	final class DoubleTag extends Tag { private $value; public function __construct(float $v) { $this->value = $v; } public function getValue() { return $this->value; } }
	final class ByteArrayTag extends Tag { private $value; public function __construct(string $v) { $this->value = $v; } public function getValue() { return $this->value; } }
	final class StringTag extends Tag { private $value; public function __construct(string $v) { $this->value = $v; } public function getValue() { return $this->value; } }
	final class ListTag extends Tag {
		private $tagType;
		private $value;
		public function __construct(array $v = [], int $t = 0) { $this->value = $v; $this->tagType = $t; }
		public function getValue() { return $this->value; }
		public function getTagType() { return $this->tagType; }
	}
	final class CompoundTag extends Tag {
		private $value;
		public function __construct(array $v = []) { $this->value = $v; }
		public function getValue() { return $this->value; }
	}
	final class IntArrayTag extends Tag { private $value; public function __construct(array $v) { $this->value = $v; } public function getValue() { return $this->value; } }
}
namespace {
	use pocketmine\nbt\NbtDataException;
	use pocketmine\nbt\TreeRoot;
	use pocketmine\nbt\tag\{ByteTag, ShortTag, IntTag, LongTag, FloatTag, DoubleTag, ByteArrayTag, StringTag, ListTag, CompoundTag, IntArrayTag};

	$c = new CompoundTag([
		"b" => new ByteTag(-120),
		"s" => new ShortTag(-30000),
		"i" => new IntTag(-123456789),
		"l" => new LongTag(-9876543210123),
		"f" => new FloatTag(1.5),
		"d" => new DoubleTag(3.141592653589793),
		"ba" => new ByteArrayTag("\x00\x01\xffabc"),
		"str" => new StringTag("Erodia NBT"),
		"list" => new ListTag([new StringTag("a"), new StringTag("b")], 8),
		"emptyList" => new ListTag([], 0),
		"ia" => new IntArrayTag([-5, 0, 42, 100000]),
		"123" => new IntTag(7),
		"nested" => new CompoundTag(["ok" => new ByteTag(1)]),
	]);
	$root = new TreeRoot($c, "rootName");

	foreach ([NBT_FORMAT_LITTLE_ENDIAN, NBT_FORMAT_NETWORK, NBT_FORMAT_BIG_ENDIAN] as $fmt) {
		$bin = nbt_write($root, $fmt);
		$offset = 0;
		$out = nbt_read($bin, $fmt, $offset);
		var_dump($offset === strlen($bin));
		var_dump($out->getName() === "rootName");
		var_dump(nbt_write($out, $fmt) === $bin);

		$multi = nbt_write_multiple([$root, $root], $fmt);
		$roots = nbt_read_multiple($multi, $fmt);
		var_dump(count($roots) === 2 && nbt_write($roots[1], $fmt) === $bin);

		$headless = nbt_write_headless($c, $fmt);
		$hoff = 0;
		$htag = nbt_read_headless($headless, $fmt, 10, $hoff);
		var_dump($hoff === strlen($headless) && nbt_write_headless($htag, $fmt) === $headless);
	}

	// Truncated buffer throws NbtDataException
	$bin = nbt_write($root, NBT_FORMAT_LITTLE_ENDIAN);
	try {
		nbt_read(substr($bin, 0, -1), NBT_FORMAT_LITTLE_ENDIAN);
		echo "FAIL trunc\n";
	} catch (NbtDataException $e) {
		echo "trunc:ok\n";
	}

	// Max depth enforced
	try {
		nbt_read($bin, NBT_FORMAT_LITTLE_ENDIAN, $o, 1);
		echo "FAIL depth\n";
	} catch (NbtDataException $e) {
		echo "depth:ok\n";
	}

	// Hard depth limit enforced even when maxDepth = 0 (prevents C stack overflow)
	try {
		nbt_read(str_repeat("\x0a\x00\x00", 600), NBT_FORMAT_LITTLE_ENDIAN);
		echo "FAIL harddepth\n";
	} catch (NbtDataException $e) {
		echo "harddepth:ok\n";
	}

	// Malicious TAG_List / TAG_IntArray claiming 2B elements must throw NbtDataException, not OOM
	foreach ([
		["list_le", "\x09\x00\x00\x01\xff\xff\xff\x7f", NBT_FORMAT_LITTLE_ENDIAN],
		["list_net", "\x09\x00\x01\xfe\xff\xff\xff\x0f", NBT_FORMAT_NETWORK],
		["intarr_le", "\x0b\x00\x00\xff\xff\xff\x7f", NBT_FORMAT_LITTLE_ENDIAN],
		["intarr_net", "\x0b\x00\xfe\xff\xff\xff\x0f", NBT_FORMAT_NETWORK],
	] as [$label, $bad, $fmt]) {
		try {
			nbt_read($bad, $fmt);
			echo "FAIL $label\n";
		} catch (NbtDataException $e) {
			echo "$label:ok\n";
		}
	}

	// Invalid IntArrayTag element type throws InvalidArgumentException instead of leaking pointer bits
	try {
		nbt_write(new TreeRoot(new IntArrayTag(["not_an_int"])), NBT_FORMAT_LITTLE_ENDIAN);
		echo "FAIL badintarr\n";
	} catch (\InvalidArgumentException $e) {
		echo "badintarr:ok\n";
	}
}
?>
--EXPECT--
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
trunc:ok
depth:ok
harddepth:ok
list_le:ok
list_net:ok
intarr_le:ok
intarr_net:ok
badintarr:ok
