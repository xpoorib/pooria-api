# Filesystem module: reading, writing and inspecting files.
# All paths are Text; directories are plain paths (no path objects yet).

use Strings.

native read_file(path as Text) as Text.
native write_file(path as Text, data as Text) as Void.
native append_file(path as Text, data as Text) as Void.
native fs_exists(path as Text) as Bool.
native fs_remove(path as Text) as Void.
native fs_mkdir(path as Text) as Void.
native fs_is_file(path as Text) as Bool.
native fs_is_dir(path as Text) as Bool.
native fs_list(path as Text) as List[Any].

function read(path as Text) as Text
  return read_file(path).
end

function write(path as Text, data as Text) as Void
  write_file(path, data).
end

function append(path as Text, data as Text) as Void
  append_file(path, data).
end

function exists(path as Text) as Bool
  return fs_exists(path).
end

function remove(path as Text) as Void
  fs_remove(path).
end

function mkdir(path as Text) as Void
  fs_mkdir(path).
end

function is_file(path as Text) as Bool
  return fs_is_file(path).
end

function is_dir(path as Text) as Bool
  return fs_is_dir(path).
end

function list(path as Text) as List[Any]
  return fs_list(path).
end

function read_lines(path as Text) as List[Any]
  return Strings.split(read_file(path), "\n").
end
