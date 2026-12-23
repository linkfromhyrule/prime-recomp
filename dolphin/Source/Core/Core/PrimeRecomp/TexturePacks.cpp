// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PrimeRecomp/TexturePacks.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <set>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <lzma.h>
#include <mz.h>
#include <mz_strm.h>
#include <mz_strm_buf.h>
#include <mz_zip.h>

namespace fs = std::filesystem;

namespace PrimeRecomp
{
namespace
{
constexpr size_t BUFFER = 1 << 20;
// What an archive may claim (its lists are read into memory; the largest pack has a few thousand files of a few GB)
constexpr u64 MOST_FILES = 500'000;
constexpr u64 MOST_BYTES = u64{1} << 40;

// ---- reading

// The parts, one after the other
class Input
{
public:
  bool Open(const std::vector<int>& parts)
  {
    for (const int fd : parts)
    {
#ifdef _WIN32
      const s64 size = _lseeki64(fd, 0, SEEK_END);
#else
      const s64 size = lseek64(fd, 0, SEEK_END);
#endif
      if (size < 0)
        return false;  // (a pipe: the file is not on this device)
      m_parts.push_back({fd, m_size, static_cast<u64>(size)});
      m_size += size;
    }
    return !m_parts.empty();
  }

  u64 Size() const { return m_size; }

  // Exactly size bytes, or false
  bool Read(u64 offset, void* to, size_t size)
  {
    if (offset > m_size || size > m_size - offset)
      return false;
    u8* out = static_cast<u8*>(to);
    for (const Part& p : m_parts)
    {
      while (size != 0 && offset >= p.start && offset < p.start + p.size)
      {
        const size_t want = static_cast<size_t>(std::min<u64>({size, p.start + p.size - offset, 1 << 30}));
#ifdef _WIN32
        if (_lseeki64(p.fd, offset - p.start, SEEK_SET) < 0)
          return false;
        const s64 got = _read(p.fd, out, static_cast<unsigned>(want));
#else
        s64 got;
        do
          got = pread64(p.fd, out, want, offset - p.start);
        while (got < 0 && errno == EINTR);
#endif
        if (got <= 0)
          return false;
        out += got;
        offset += got;
        size -= got;
      }
    }
    return size == 0;
  }

private:
  struct Part
  {
    int fd;
    u64 start;
    u64 size;
  };
  std::vector<Part> m_parts;
  u64 m_size = 0;
};

struct Entry
{
  std::string path;  // UTF-8, with '/'
  u64 size = 0;
};

// What is done with the contents. Begin: whether entry i is wanted; then Data (any number of times) and End.
class Sink
{
public:
  virtual ~Sink() = default;
  virtual bool Wants(size_t entry) = 0;
  virtual PackResult Begin(size_t entry) = 0;
  virtual PackResult Data(const u8* data, size_t size) = 0;
  virtual PackResult End() = 0;
};

class Archive
{
public:
  virtual ~Archive() = default;
  virtual PackResult Open() = 0;
  virtual PackResult Extract(Sink* sink) = 0;
  std::vector<Entry> entries;
};

// ---- .zip

struct ZipStream
{
  mz_stream stream;  // (first: minizip casts)
  Input* input;
  s64 position;
};

mz_stream_vtbl s_zip_stream = {
    [](void*, const char*, int32_t) -> int32_t { return MZ_OK; },
    [](void*) -> int32_t { return MZ_OK; },
    [](void* s, void* buf, int32_t size) -> int32_t {
      auto* z = static_cast<ZipStream*>(s);
      const u64 left = z->input->Size() - std::min<u64>(z->position, z->input->Size());
      const int32_t n = static_cast<int32_t>(std::min<u64>(size, left));
      if (!z->input->Read(z->position, buf, n))
        return MZ_READ_ERROR;
      z->position += n;
      return n;
    },
    [](void*, const void*, int32_t) -> int32_t { return MZ_WRITE_ERROR; },
    [](void* s) -> int64_t { return static_cast<ZipStream*>(s)->position; },
    [](void* s, int64_t offset, int32_t origin) -> int32_t {
      auto* z = static_cast<ZipStream*>(s);
      const s64 size = static_cast<s64>(z->input->Size());
      const s64 base = origin == MZ_SEEK_SET ? 0 : origin == MZ_SEEK_CUR ? z->position : size;
      if (offset < -base || offset > size - base)
        return MZ_SEEK_ERROR;
      z->position = base + offset;
      return MZ_OK;
    },
    [](void*) -> int32_t { return MZ_OK; },
    [](void*) -> int32_t { return MZ_OK; },
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};

class ZipArchive final : public Archive
{
public:
  explicit ZipArchive(Input* input) : m_raw{{&s_zip_stream, nullptr}, input, 0} {}
  ~ZipArchive() override
  {
    if (m_zip)
    {
      mz_zip_close(m_zip);
      mz_zip_delete(&m_zip);
    }
    if (m_buffered)
      mz_stream_buffered_delete(&m_buffered);
  }

  PackResult Open() override
  {
    m_buffered = mz_stream_buffered_create();
    m_zip = mz_zip_create();
    if (!m_buffered || !m_zip)
      return PackResult::Unsupported;
    mz_stream_set_base(m_buffered, &m_raw);
    // (its list of files is at its end)
    if (mz_stream_open(m_buffered, nullptr, MZ_OPEN_MODE_READ) != MZ_OK ||
        mz_zip_open(m_zip, m_buffered, MZ_OPEN_MODE_READ) != MZ_OK)
      return PackResult::Incomplete;
    int32_t err = mz_zip_goto_first_entry(m_zip);
    for (; err == MZ_OK; err = mz_zip_goto_next_entry(m_zip))
    {
      mz_zip_file* info = nullptr;
      if (mz_zip_entry_get_info(m_zip, &info) != MZ_OK || !info->filename || info->uncompressed_size < 0)
        return PackResult::Damaged;
      Entry e;
      e.path = info->filename;
      std::ranges::replace(e.path, '\\', '/');
      if (mz_zip_entry_is_dir(m_zip) != MZ_OK)
        e.size = info->uncompressed_size;
      else if (!e.path.ends_with('/'))
        e.path += '/';
      if (entries.size() == MOST_FILES)
        return PackResult::Unsupported;
      entries.push_back(std::move(e));
    }
    return err == MZ_END_OF_LIST ? PackResult::Ok : PackResult::Damaged;
  }

  PackResult Extract(Sink* sink) override
  {
    std::vector<u8> buffer(BUFFER);
    int32_t err = mz_zip_goto_first_entry(m_zip);
    for (size_t i = 0; err == MZ_OK && i < entries.size(); i++, err = mz_zip_goto_next_entry(m_zip))
    {
      if (!sink->Wants(i))
        continue;
      mz_zip_file* info = nullptr;
      if (mz_zip_entry_get_info(m_zip, &info) != MZ_OK)
        return PackResult::Damaged;
      if (info->flag & MZ_ZIP_FLAG_ENCRYPTED)
        return PackResult::Unsupported;
      const u32 known_crc = info->crc;
      u32 crc = 0;
      const int32_t opened = mz_zip_entry_read_open(m_zip, 0, nullptr);
      if (opened != MZ_OK)
        return opened == MZ_SUPPORT_ERROR ? PackResult::Unsupported : PackResult::Damaged;
      PackResult r = sink->Begin(i);
      u64 left = entries[i].size;
      while (r == PackResult::Ok && left != 0)
      {
        const int32_t n = mz_zip_entry_read(m_zip, buffer.data(), static_cast<int32_t>(std::min<u64>(left, BUFFER)));
        if (n <= 0)
          r = PackResult::Damaged;
        else
          r = sink->Data(buffer.data(), n);
        crc = lzma_crc32(buffer.data(), std::max(n, 0), crc);
        left -= std::max(n, 0);
      }
      // (minizip compares the checksum too, but not if the compressed size is wrong)
      const int32_t closed = mz_zip_entry_close(m_zip);
      if (r == PackResult::Ok && (closed != MZ_OK || crc != known_crc))
        r = PackResult::Damaged;
      if (r == PackResult::Ok)
        r = sink->End();
      if (r != PackResult::Ok)
        return r;
    }
    return err == MZ_OK || err == MZ_END_OF_LIST ? PackResult::Ok : PackResult::Damaged;
  }

private:
  ZipStream m_raw;
  void* m_buffered = nullptr;
  void* m_zip = nullptr;
};

// ---- .7z (format: 7zFormat.txt of the LZMA SDK)

constexpr std::array<u8, 6> SEVEN_ZIP_SIGNATURE = {'7', 'z', 0xBC, 0xAF, 0x27, 0x1C};

// The bytes of a header. After a read past its end, ok is false and everything reads as 0.
struct HeaderReader
{
  const u8* p;
  const u8* end;
  bool ok = true;

  u64 Left() const { return end - p; }
  u8 Byte()
  {
    if (p == end)
    {
      ok = false;
      return 0;
    }
    return *p++;
  }
  u32 U32()
  {
    u32 v = 0;
    for (int i = 0; i < 4; i++)
      v |= static_cast<u32>(Byte()) << (8 * i);
    return v;
  }
  u64 Number()
  {
    const u8 first = Byte();
    u64 v = 0;
    for (int i = 0; i < 8; i++)
    {
      const u8 mask = 0x80 >> i;
      if (!(first & mask))
        return v | static_cast<u64>(first & (mask - 1)) << (8 * i);
      v |= static_cast<u64>(Byte()) << (8 * i);
    }
    return v;
  }
  // A count of things that each take room in a header: what cannot be true ends the reading (instead of asking for the memory)
  size_t Count(u64 most)
  {
    const u64 n = Number();
    if (n > most)
      ok = false;
    return ok ? static_cast<size_t>(n) : 0;
  }
  void Skip(u64 n)
  {
    if (n > Left())
    {
      ok = false;
      p = end;
      return;
    }
    p += n;
  }
  std::vector<bool> Bits(size_t n)
  {
    std::vector<bool> bits(n);
    u8 b = 0;
    for (size_t i = 0; i < n; i++)
    {
      if (i % 8 == 0)
        b = Byte();
      bits[i] = (b >> (7 - i % 8)) & 1;
    }
    return bits;
  }
  std::vector<bool> OptionalBits(size_t n) { return Byte() ? std::vector<bool>(n, true) : Bits(n); }
  std::vector<std::optional<u32>> Digests(size_t n)
  {
    const std::vector<bool> has = OptionalBits(n);
    std::vector<std::optional<u32>> crc(n);
    for (size_t i = 0; i < n && ok; i++)
    {
      if (has[i])
        crc[i] = U32();
    }
    return crc;
  }
};

struct Coder
{
  u64 method = 0;
  std::vector<u8> properties;
};

// A compressed stream, which can hold many files
struct Folder
{
  std::vector<Coder> coders;  // from the contents to the packed data
  bool supported = true;
  size_t main = 0;  // which of unpack_sizes is the contents'
  std::vector<u64> unpack_sizes;
  std::optional<u32> crc;
  u64 pack_offset = 0;
  u64 pack_size = 0;
  std::vector<u64> file_sizes;
  std::vector<std::optional<u32>> file_crcs;

  u64 Size() const { return unpack_sizes[main]; }
};

constexpr u64 METHOD_COPY = 0, METHOD_DELTA = 3, METHOD_LZMA2 = 0x21, METHOD_LZMA = 0x030101;
// More than any setting of 7-Zip's window needs here in practice; the app has a few GB at most
constexpr u64 MOST_DECODER_MEMORY = u64{1600} << 20;

// Unpacks a folder from its beginning
class FolderReader
{
public:
  FolderReader(Input* input, const Folder& folder) : m_input(input), m_folder(folder) {}
  FolderReader(const FolderReader&) = delete;
  FolderReader& operator=(const FolderReader&) = delete;
  ~FolderReader()
  {
    lzma_end(&m_lzma);
    for (const lzma_filter& f : m_filters)
      std::free(f.options);
  }

  PackResult Open()
  {
    m_offset = m_folder.pack_offset;
    m_left = m_folder.pack_size;
    if (!m_folder.supported)
      return PackResult::Unsupported;
    for (const Coder& c : m_folder.coders)
    {
      if (c.method == METHOD_COPY)
        continue;
      lzma_filter f{};
      f.id = c.method == METHOD_LZMA ? LZMA_FILTER_LZMA1 : c.method == METHOD_LZMA2 ? LZMA_FILTER_LZMA2 : LZMA_FILTER_DELTA;
      if (lzma_properties_decode(&f, nullptr, c.properties.data(), c.properties.size()) != LZMA_OK)
        return PackResult::Damaged;
      m_filters.push_back(f);
    }
    m_copy = m_filters.empty();
    m_buffer.resize(BUFFER);
    if (m_copy)
      return PackResult::Ok;
    m_filters.push_back({LZMA_VLI_UNKNOWN, nullptr});
    if (lzma_raw_decoder_memusage(m_filters.data()) > MOST_DECODER_MEMORY)
      return PackResult::Unsupported;
    return lzma_raw_decoder(&m_lzma, m_filters.data()) == LZMA_OK ? PackResult::Ok : PackResult::Unsupported;
  }

  // Exactly size bytes
  PackResult Read(u8* to, size_t size)
  {
    if (m_copy)
    {
      if (size > m_left)
        return PackResult::Damaged;
      if (!m_input->Read(m_offset, to, size))
        return PackResult::ReadError;
      m_offset += size;
      m_left -= size;
      return PackResult::Ok;
    }
    m_lzma.next_out = to;
    m_lzma.avail_out = size;
    while (m_lzma.avail_out != 0)
    {
      if (m_lzma.avail_in == 0 && m_left != 0)
      {
        const size_t n = static_cast<size_t>(std::min<u64>(m_left, BUFFER));
        if (!m_input->Read(m_offset, m_buffer.data(), n))
          return PackResult::ReadError;
        m_offset += n;
        m_left -= n;
        m_lzma.next_in = m_buffer.data();
        m_lzma.avail_in = n;
      }
      const lzma_ret r = lzma_code(&m_lzma, LZMA_RUN);
      if (r == LZMA_STREAM_END ? m_lzma.avail_out != 0 : r != LZMA_OK)
        return PackResult::Damaged;  // (also LZMA_BUF_ERROR: the data ended too early)
    }
    return PackResult::Ok;
  }

private:
  Input* m_input;
  const Folder& m_folder;
  lzma_stream m_lzma = LZMA_STREAM_INIT;
  std::vector<lzma_filter> m_filters;
  std::vector<u8> m_buffer;
  bool m_copy = false;
  u64 m_offset = 0;
  u64 m_left = 0;
};

class SevenZipArchive final : public Archive
{
public:
  explicit SevenZipArchive(Input* input) : m_input(input) {}

  PackResult Open() override
  {
    std::array<u8, 32> start;
    if (!m_input->Read(0, start.data(), start.size()))
      return PackResult::Incomplete;
    HeaderReader r{start.data() + 8, start.data() + start.size()};
    const u32 start_crc = r.U32();
    if (lzma_crc32(start.data() + 12, 20, 0) != start_crc)
      return PackResult::Damaged;
    const auto u64le = [&] { const u64 low = r.U32(); return low | static_cast<u64>(r.U32()) << 32; };
    const u64 offset = u64le(), size = u64le();
    const u32 crc = r.U32();
    if (size == 0)
      return offset == 0 ? PackResult::Ok : PackResult::Damaged;  // (an empty archive)
    const u64 after = m_input->Size() - 32;
    if (offset > after || size > after - offset)
      return PackResult::Incomplete;
    if (size > MOST_HEADER)
      return PackResult::Unsupported;
    std::vector<u8> header(size);
    if (!m_input->Read(32 + offset, header.data(), header.size()))
      return PackResult::ReadError;
    if (lzma_crc32(header.data(), header.size(), 0) != crc)
      return PackResult::Damaged;
    // The header itself is usually compressed, sometimes more than once
    for (int round = 0; round < 8; round++)
    {
      HeaderReader h{header.data(), header.data() + header.size()};
      const u8 id = h.Byte();
      if (id == ID_HEADER)
        return ReadHeader(&h);
      if (id != ID_ENCODED_HEADER)
        return PackResult::Damaged;
      std::vector<Folder> folders;
      if (!ReadStreams(&h, &folders) || folders.size() != 1)
        return PackResult::Damaged;
      const Folder& f = folders[0];
      if (f.Size() == 0 || f.Size() > MOST_HEADER)
        return PackResult::Unsupported;
      FolderReader reader(m_input, f);
      if (const PackResult opened = reader.Open(); opened != PackResult::Ok)
        return opened;
      std::vector<u8> next(f.Size());
      if (const PackResult read = reader.Read(next.data(), next.size()); read != PackResult::Ok)
        return read;
      if (f.crc && lzma_crc32(next.data(), next.size(), 0) != *f.crc)
        return PackResult::Damaged;
      header = std::move(next);
    }
    return PackResult::Damaged;
  }

  PackResult Extract(Sink* sink) override
  {
    std::vector<u8> buffer(BUFFER);
    size_t next = 0;  // of m_with_data
    for (const Folder& f : m_folders)
    {
      const size_t first = next;
      next += f.file_sizes.size();
      size_t end = next;  // after the last file that is wanted
      while (end != first && !sink->Wants(m_with_data[end - 1]))
        end--;
      if (end == first)
        continue;
      FolderReader reader(m_input, f);
      if (const PackResult opened = reader.Open(); opened != PackResult::Ok)
        return opened;
      for (size_t i = first; i < end; i++)
      {
        const bool wanted = sink->Wants(m_with_data[i]);
        PackResult r = wanted ? sink->Begin(m_with_data[i]) : PackResult::Ok;
        u32 crc = 0;
        for (u64 left = f.file_sizes[i - first]; r == PackResult::Ok && left != 0;)
        {
          const size_t n = static_cast<size_t>(std::min<u64>(left, BUFFER));
          r = reader.Read(buffer.data(), n);
          left -= n;
          if (r != PackResult::Ok)
            break;
          if (wanted)
          {
            crc = lzma_crc32(buffer.data(), n, crc);
            r = sink->Data(buffer.data(), n);
          }
          else
          {
            r = sink->Data(nullptr, 0);  // (only looks whether to stop)
          }
        }
        if (r == PackResult::Ok && wanted)
        {
          const auto& known = f.file_crcs[i - first];
          r = known && *known != crc ? PackResult::Damaged : sink->End();
        }
        if (r != PackResult::Ok)
          return r;
      }
    }
    return PackResult::Ok;
  }

private:
  enum : u8
  {
    ID_END = 0,
    ID_HEADER = 1,
    ID_ARCHIVE_PROPERTIES = 2,
    ID_ADDITIONAL_STREAMS = 3,
    ID_MAIN_STREAMS = 4,
    ID_FILES = 5,
    ID_PACK_INFO = 6,
    ID_UNPACK_INFO = 7,
    ID_SUBSTREAMS = 8,
    ID_SIZE = 9,
    ID_CRC = 10,
    ID_FOLDER = 11,
    ID_CODERS_UNPACK_SIZE = 12,
    ID_NUM_UNPACK_STREAM = 13,
    ID_EMPTY_STREAM = 14,
    ID_NAMES = 17,
    ID_ENCODED_HEADER = 23,
  };
  static constexpr u64 MOST_HEADER = 64 << 20;
  static constexpr u64 MOST_FOLDERS = 200'000;  // (one for each file in an archive that is not "solid")

  static bool ReadFolder(HeaderReader* h, Folder* f)
  {
    const size_t count = h->Count(32);
    if (count == 0)
      return false;
    std::vector<Coder> coders(count);
    for (Coder& c : coders)
    {
      const u8 flags = h->Byte();
      const int id_size = flags & 15;
      if (id_size > 8 || flags & 0xC0)
        return false;
      for (int i = 0; i < id_size; i++)
        c.method = c.method << 8 | h->Byte();
      if (flags & 0x10)
      {
        // several streams in or out (BCJ2): only for programs
        const size_t in = h->Count(32), out = h->Count(32);
        if (in != 1 || out != 1)
          return f->supported = false;
      }
      if (flags & 0x20)
      {
        const size_t n = h->Count(h->Left());
        c.properties.assign(h->p, h->p + n);
        h->Skip(n);
      }
    }
    // Each coder but the last gets its input from another one's output
    std::vector<int> from(count, -1);
    std::vector<bool> used(count);
    for (size_t i = 0; i + 1 < count; i++)
    {
      const size_t in = h->Count(count - 1), out = h->Count(count - 1);
      if (!h->ok || from[in] != -1 || used[out])
        return false;
      from[in] = static_cast<int>(out);
      used[out] = true;
    }
    f->main = std::ranges::find(used, false) - used.begin();
    for (int i = static_cast<int>(f->main); i != -1; i = from[i])
    {
      if (f->coders.size() == count)
        return false;
      f->coders.push_back(coders[i]);
    }
    if (f->coders.size() != count)
      return false;
    f->unpack_sizes.resize(count);
    // Known methods, and the way liblzma wants them: one of the LZMAs, last
    size_t lzma = 0, delta = 0;
    for (const Coder& c : f->coders)
    {
      if (c.method == METHOD_LZMA || c.method == METHOD_LZMA2)
        lzma++;
      else if (c.method == METHOD_DELTA && lzma == 0)
        delta++;
      else if (c.method != METHOD_COPY)
        f->supported = false;
    }
    if (lzma > 1 || delta > 3 || (delta != 0 && lzma == 0))
      f->supported = false;
    return h->ok;
  }

  // The part of a header about the compressed streams, after its ID
  bool ReadStreams(HeaderReader* h, std::vector<Folder>* folders)
  {
    u64 pack_position = 0;
    std::vector<u64> pack_sizes;
    u8 id = h->Byte();
    if (id == ID_PACK_INFO)
    {
      pack_position = h->Number();
      pack_sizes.resize(h->Count(std::min(MOST_FOLDERS, h->Left())));
      while ((id = h->Byte()) != ID_END && h->ok)
      {
        if (id == ID_SIZE)
        {
          for (u64& s : pack_sizes)
            s = h->Number();
        }
        else if (id == ID_CRC)
        {
          h->Digests(pack_sizes.size());
        }
        else
        {
          return false;
        }
      }
      id = h->Byte();
    }
    if (id == ID_UNPACK_INFO)
    {
      if (h->Byte() != ID_FOLDER)
        return false;
      const size_t count = h->Count(std::min(MOST_FOLDERS, h->Left()));
      if (h->Byte() != 0)  // (kept elsewhere: never seen)
        return false;
      // (one by one: a false count ends at the end of the header, before it costs memory)
      for (size_t i = 0; i < count; i++)
      {
        Folder& f = folders->emplace_back();
        if (!ReadFolder(h, &f))
        {
          m_unsupported |= !f.supported;
          return false;
        }
      }
      if (h->Byte() != ID_CODERS_UNPACK_SIZE)
        return false;
      for (Folder& f : *folders)
      {
        for (u64& s : f.unpack_sizes)
          s = h->Number();
      }
      while ((id = h->Byte()) != ID_END && h->ok)
      {
        if (id != ID_CRC)
          return false;
        const auto crcs = h->Digests(folders->size());
        for (size_t i = 0; i < crcs.size(); i++)
          (*folders)[i].crc = crcs[i];
      }
      id = h->Byte();
    }
    if (pack_sizes.size() < folders->size())
      return false;
    const u64 available = m_input->Size() - 32;
    u64 offset = pack_position;
    for (size_t i = 0; i < folders->size(); i++)
    {
      Folder& f = (*folders)[i];
      if (offset > available || pack_sizes[i] > available - offset)
        return false;
      f.pack_offset = 32 + offset;
      f.pack_size = pack_sizes[i];
      offset += pack_sizes[i];
      f.file_sizes = {f.Size()};
      f.file_crcs = {f.crc};
    }
    if (id == ID_SUBSTREAMS)
    {
      id = h->Byte();
      if (id == ID_NUM_UNPACK_STREAM)
      {
        u64 all = 0;
        for (Folder& f : *folders)
        {
          const size_t n = h->Count(MOST_FILES);
          if (!h->ok || (all += n) > MOST_FILES)
            return false;
          f.file_sizes.assign(n, 0);
          f.file_crcs.assign(n, std::nullopt);
        }
        id = h->Byte();
      }
      for (Folder& f : *folders)
      {
        if (f.file_sizes.empty())
          continue;
        u64 left = f.Size();
        for (size_t i = 0; i + 1 < f.file_sizes.size(); i++)
        {
          const u64 s = id == ID_SIZE ? h->Number() : 0;
          if (!h->ok || s > left)
            return false;
          f.file_sizes[i] = s;
          left -= s;
        }
        f.file_sizes.back() = left;
      }
      if (id == ID_SIZE)
        id = h->Byte();
      // (the checksum of a stream with one file is given above, if at all)
      const auto known = [](const Folder& f) { return f.file_sizes.size() == 1 && f.crc; };
      for (Folder& f : *folders)
      {
        if (known(f))
          f.file_crcs = {f.crc};
      }
      for (; id != ID_END && h->ok; id = h->Byte())
      {
        if (id != ID_CRC)
          return false;
        size_t n = 0;
        for (const Folder& f : *folders)
          n += known(f) ? 0 : f.file_sizes.size();
        const auto crcs = h->Digests(n);
        size_t k = 0;
        for (Folder& f : *folders)
        {
          if (known(f))
            continue;
          for (auto& crc : f.file_crcs)
            crc = crcs[k++];
        }
      }
      id = h->Byte();
    }
    return h->ok && id == ID_END;
  }

  PackResult ReadHeader(HeaderReader* h)
  {
    const auto bad = [&] { return m_unsupported ? PackResult::Unsupported : PackResult::Damaged; };
    u8 id = h->Byte();
    if (id == ID_ARCHIVE_PROPERTIES)
    {
      while (h->Byte() != ID_END && h->ok)
        h->Skip(h->Number());
      id = h->Byte();
    }
    if (id == ID_ADDITIONAL_STREAMS)
    {
      std::vector<Folder> unused;
      if (!ReadStreams(h, &unused))
        return bad();
      id = h->Byte();
    }
    if (id == ID_MAIN_STREAMS)
    {
      if (!ReadStreams(h, &m_folders))
        return bad();
      id = h->Byte();
    }
    if (id == ID_END)
      return PackResult::Ok;
    if (id != ID_FILES)
      return bad();
    // (each has at least the end of its name, 2 bytes)
    const size_t count = h->Count(std::min(MOST_FILES, h->Left() / 2));
    entries.resize(count);
    std::vector<bool> empty(count);
    while ((id = h->Byte()) != ID_END && h->ok)
    {
      const u64 size = h->Number();
      if (size > h->Left())
        return bad();
      HeaderReader r{h->p, h->p + size};
      h->Skip(size);
      if (id == ID_EMPTY_STREAM)
      {
        empty = r.Bits(count);
      }
      else if (id == ID_NAMES)
      {
        if (r.Byte() != 0)
          return bad();
        for (Entry& e : entries)
          e.path = ReadName(&r);
      }
      if (!r.ok)
        return bad();
    }
    if (!h->ok)
      return bad();
    std::vector<u64> sizes;
    for (const Folder& f : m_folders)
      sizes.insert(sizes.end(), f.file_sizes.begin(), f.file_sizes.end());
    for (size_t i = 0; i < count; i++)
    {
      if (empty[i])
        continue;
      if (m_with_data.size() == sizes.size())
        return bad();
      entries[i].size = sizes[m_with_data.size()];
      m_with_data.push_back(i);
    }
    return m_with_data.size() == sizes.size() ? PackResult::Ok : bad();
  }

  // UTF-16 to UTF-8
  static std::string ReadName(HeaderReader* r)
  {
    std::string s;
    const auto unit = [&] { const u32 low = r->Byte(); return low | static_cast<u32>(r->Byte()) << 8; };
    for (u32 c; (c = unit()) != 0;)
    {
      if (c >= 0xD800 && c < 0xDC00)
      {
        const u32 low = unit();
        c = low >= 0xDC00 && low < 0xE000 ? 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00) : '_';
        if (low == 0)
          break;
      }
      else if (c >= 0xDC00 && c < 0xE000)
      {
        c = '_';
      }
      if (c < 0x80)
      {
        s += static_cast<char>(c == '\\' ? '/' : c);
      }
      else
      {
        if (c < 0x800)
        {
          s += static_cast<char>(0xC0 | c >> 6);
        }
        else
        {
          if (c < 0x10000)
          {
            s += static_cast<char>(0xE0 | c >> 12);
          }
          else
          {
            s += static_cast<char>(0xF0 | c >> 18);
            s += static_cast<char>(0x80 | (c >> 12 & 63));
          }
          s += static_cast<char>(0x80 | (c >> 6 & 63));
        }
        s += static_cast<char>(0x80 | (c & 63));
      }
    }
    return s;
  }

  Input* m_input;
  std::vector<Folder> m_folders;
  std::vector<size_t> m_with_data;  // the entries that have contents, in the order of the folders
  bool m_unsupported = false;
};

// ---- names

std::string Lower(std::string_view s)
{
  std::string r(s);
  for (char& c : r)
    c = c >= 'A' && c <= 'Z' ? c + 32 : c;
  return r;
}

std::vector<std::string_view> Split(std::string_view path)
{
  std::vector<std::string_view> parts;
  while (true)
  {
    const size_t slash = path.find('/');
    if (slash != 0 && !path.empty())
      parts.push_back(path.substr(0, slash));
    if (slash == path.npos)
      return parts;
    path.remove_prefix(slash + 1);
  }
}

bool IsTexture(std::string_view name)
{
  const std::string lower = Lower(name);
  return lower.starts_with("tex1_") && (lower.ends_with(".png") || lower.ends_with(".dds"));
}

// A name that the device's storage takes. (Those of textures are plain; folders can be called anything.)
std::string Clean(std::string_view name)
{
  std::string s;
  for (const char c : name)
    s += static_cast<u8>(c) < 0x20 || static_cast<u8>(c) >= 0x7F || strchr("\\/:*?\"<>|", c) ? '_' : c;
  while (!s.empty() && (s.back() == ' ' || s.back() == '.'))
    s.pop_back();
  return s.empty() ? "_" : s;
}

// "Prime 2" for "Metroid Prime 2 HD.7z.001"
std::optional<std::string> GameName(std::string_view name)
{
  const std::string lower = Lower(name);
  for (size_t at = 0; (at = lower.find("prime", at)) != lower.npos;)
  {
    at += 5;
    size_t i = at;
    while (i < lower.size() && (lower[i] == ' ' || lower[i] == '_' || lower[i] == '-' || lower[i] == '.'))
      i++;
    if (i < lower.size() && lower[i] >= '1' && lower[i] <= '3' && (i + 1 == lower.size() || !std::isalnum(static_cast<u8>(lower[i + 1]))))
      return std::string("Prime ") + lower[i];
  }
  return std::nullopt;
}

std::string_view Stem(std::string_view archive)
{
  const std::string lower = Lower(archive);
  for (const std::string_view ending : {".7z", ".zip"})
  {
    const size_t at = lower.rfind(ending);
    if (at != lower.npos && at != 0)
      return archive.substr(0, at);
  }
  return archive;
}

// ---- writing

class Installer final : public Sink
{
public:
  Installer(std::vector<std::string> targets, fs::path staging, PackProgress* progress)
      : m_targets(std::move(targets)), m_staging(std::move(staging)), m_progress(progress)
  {
  }
  ~Installer() override
  {
    if (m_file)
      std::fclose(m_file);
  }

  bool Wants(size_t entry) override { return !m_targets[entry].empty(); }

  PackResult Begin(size_t entry) override
  {
    if (m_progress->cancel)
      return PackResult::Cancelled;
    const fs::path path = m_staging / m_targets[entry];
    std::error_code error;
    if (path.parent_path() != m_folder)
    {
      m_folder = path.parent_path();
      fs::create_directories(m_folder, error);
      if (error)
        return Failed(error == std::errc::no_space_on_device);
    }
#ifdef _WIN32
    m_file = _wfopen(path.c_str(), L"wb");
#else
    m_file = std::fopen(path.c_str(), "wb");
#endif
    return m_file ? PackResult::Ok : Failed(errno == ENOSPC);
  }

  PackResult Data(const u8* data, size_t size) override
  {
    if (m_progress->cancel)
      return PackResult::Cancelled;
    if (size != 0 && std::fwrite(data, 1, size, m_file) != size)
      return Failed(errno == ENOSPC);
    m_progress->done += size;
    return PackResult::Ok;
  }

  PackResult End() override
  {
    const int closed = std::fclose(m_file);
    m_file = nullptr;
    if (closed != 0)
      return Failed(errno == ENOSPC);
    m_progress->files++;
    return PackResult::Ok;
  }

private:
  static PackResult Failed(bool full) { return full ? PackResult::NoStorage : PackResult::WriteError; }

  std::vector<std::string> m_targets;
  fs::path m_staging;
  PackProgress* m_progress;
  fs::path m_folder;
  std::FILE* m_file = nullptr;
};

// Moves what is in `from` into `to`. A folder that is there already keeps its other files (an addition to a pack must not remove the
// pack); files of the same name are replaced.
bool MoveInto(const fs::path& from, const fs::path& to)
{
  std::error_code error;
  std::vector<fs::path> names;
  for (fs::directory_iterator it(from, error), end; !error && it != end; it.increment(error))
    names.push_back(it->path().filename());
  if (error)
    return false;
  for (const fs::path& name : names)
  {
    std::error_code ignored;
    if (fs::is_directory(from / name, ignored) && fs::is_directory(to / name, ignored))
    {
      if (!MoveInto(from / name, to / name))
        return false;
      continue;
    }
    fs::rename(from / name, to / name, error);
    if (error)
      return false;
  }
  return true;
}

// Whether MoveInto can work: no file where a folder of the same name has to go, or the other way round
bool CanMoveInto(const fs::path& from, const fs::path& to)
{
  std::error_code error;
  for (fs::directory_iterator it(from, error), end; !error && it != end; it.increment(error))
  {
    std::error_code ignored;
    const fs::path target = to / it->path().filename();
    if (!fs::exists(target, ignored))
      continue;
    const bool folder = fs::is_directory(it->path(), ignored);
    if (folder != fs::is_directory(target, ignored) || (folder && !CanMoveInto(it->path(), target)))
      return false;
  }
  return !error;
}

// In the staging folder: the pack's files, and a mark that all of them are there
constexpr const char* STAGED_FILES = "files";
constexpr const char* STAGED_MARK = "complete";

bool WriteMark(const fs::path& path)
{
#ifdef _WIN32
  std::FILE* f = _wfopen(path.c_str(), L"wb");
#else
  std::FILE* f = std::fopen(path.c_str(), "wb");
#endif
  return f && std::fclose(f) == 0;
}
}  // namespace

bool FinishTexturePack(const fs::path& textures, const fs::path& staging)
{
  std::error_code error;
  const fs::path staged = staging / STAGED_FILES;
  if (fs::exists(staging / STAGED_MARK, error) && fs::exists(staged, error) && !MoveInto(staged, textures))
    return false;  // (the rest stays there, for the next time)
  // The mark last: ended in here, what is left of the files is nothing or empty folders
  fs::remove_all(staged, error);
  fs::remove_all(staging, error);
  return true;
}

std::string PackFileTarget(std::string_view path, std::string_view archive_name, std::string_view common)
{
  const std::vector<std::string_view> parts = Split(path);
  if (parts.empty() || path.ends_with('/') || !IsTexture(parts.back()))
    return {};
  for (const std::string_view p : parts)
  {
    if (p == "." || p == "..")
      return {};
  }
  size_t first = parts.size();  // of the folders to keep
  for (size_t i = 0; i + 1 < parts.size(); i++)
  {
    const std::string lower = Lower(parts[i]);
    // Alternatives that the pack's author leaves to the player
    if (lower == "extras")
      return {};
    if (first == parts.size() && (lower == "r3m" || lower == "r3me01"))
      first = i + 1;
  }
  std::string target;
  if (first + 1 < parts.size())
  {
    // Made for this game: the pack's own folders, whose names put them in order
    for (size_t i = first; i < parts.size(); i++)
      target += (i == first ? "" : "/") + Clean(parts[i]);
    return target;
  }
  // Others: a folder of their own, after those of the interface and the button icons (the first one with a texture wins)
  auto name = GameName(archive_name);
  if (!name)
    name = GameName(common);
  target = "2HD - " + (name ? *name : Clean(Stem(archive_name)));
  for (const std::string_view p : Split(path.starts_with(common) ? path.substr(common.size()) : path))
    target += "/" + Clean(p);
  return target;
}

PackResult InstallTexturePack(const std::vector<int>& parts, const std::string& archive_name, const fs::path& textures,
                              const fs::path& staging, PackProgress* progress, std::string* log)
{
  progress->done = progress->total = progress->short_bytes = 0;
  progress->files = 0;
  Input input;
  if (!input.Open(parts))
    return PackResult::ReadError;
  std::array<u8, 6> start{};
  if (input.Size() == 0)
    return PackResult::Incomplete;
  if (input.Size() >= start.size() && !input.Read(0, start.data(), start.size()))
    return PackResult::ReadError;

  std::unique_ptr<Archive> archive;
  if (start == SEVEN_ZIP_SIGNATURE)
    archive = std::make_unique<SevenZipArchive>(&input);
  else if (start[0] == 'P' && start[1] == 'K' && start[2] < 9 && start[3] < 9)
    archive = std::make_unique<ZipArchive>(&input);
  else
    return PackResult::NotAnArchive;
  if (const PackResult opened = archive->Open(); opened != PackResult::Ok)
    return opened;

  // The folder that all textures are in
  std::optional<std::string> common;
  for (const Entry& e : archive->entries)
  {
    const size_t name = e.path.rfind('/') + 1;  // (npos + 1 = 0)
    if (!IsTexture(std::string_view(e.path).substr(name)))
      continue;
    const std::string folder = e.path.substr(0, name);
    if (!common)
      common = folder;
    while (!folder.starts_with(*common))
    {
      common->pop_back();
      common->resize(common->rfind('/') + 1);
    }
  }
  if (!common)
    return PackResult::NoTextures;

  std::vector<std::string> targets;
  std::set<std::string> taken;
  std::set<std::string> folders;
  u64 bytes = 0, files = 0;
  for (const Entry& e : archive->entries)
  {
    std::string target = e.size == 0 ? std::string() : PackFileTarget(e.path, archive_name, *common);
    if (!target.empty() && !taken.insert(Lower(target)).second)
      target.clear();  // (the same name twice)
    if (!target.empty())
    {
      if (e.size > MOST_BYTES - bytes)
        return PackResult::Damaged;  // (and the sums below cannot overflow)
      bytes += e.size;
      files++;
      folders.insert(target.substr(0, target.find('/')));
    }
    targets.push_back(std::move(target));
  }
  if (files == 0)
    return PackResult::NoTextures;
  *log += std::to_string(files) + " textures, " + std::to_string(bytes >> 20) + " MB, into";
  for (const std::string& f : folders)
    *log += " [" + f + "]";
  progress->total = bytes;

  std::error_code error;
  FinishTexturePack(textures, staging);  // (left by an app that was ended)
  fs::remove_all(staging, error);
  const fs::path staged = staging / STAGED_FILES;
  fs::create_directories(staged, error);
  if (!error)
    fs::create_directories(textures, error);
  if (error)
    return error == std::errc::no_space_on_device ? PackResult::NoStorage : PackResult::WriteError;
  // Each file takes whole blocks; and some room is left for the rest of the device
  const u64 needed = bytes + files * 4096 + (u64{200} << 20);
  const fs::space_info space = fs::space(staging, error);
  PackResult result = PackResult::Ok;
  if (!error && space.available < needed)
  {
    progress->short_bytes = needed - space.available;
    result = PackResult::NoStorage;
  }
  if (result == PackResult::Ok)
  {
    Installer installer(std::move(targets), staged, progress);
    result = archive->Extract(&installer);
  }
  if (result == PackResult::Ok && static_cast<u64>(progress->files) != files)
    result = PackResult::Damaged;
  if (result == PackResult::Ok && !CanMoveInto(staged, textures))
    result = PackResult::WriteError;
  // From the mark on the pack counts as installed: if the app is ended while the files are moved, FinishTexturePack moves the rest
  if (result == PackResult::Ok && !WriteMark(staging / STAGED_MARK))
    result = PackResult::WriteError;
  if (result == PackResult::Ok)
    return FinishTexturePack(textures, staging) ? PackResult::Ok : PackResult::WriteError;
  fs::remove_all(staging, error);
  return result;
}
}  // namespace PrimeRecomp
