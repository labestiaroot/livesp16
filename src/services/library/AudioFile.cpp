// WAV / AIFF / AIFC / FLAC header walk and PCM conversion (AudioFile.h).
#include "services/library/AudioFile.h"

#include "services/library/FlacDecoder.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <system_error>

#if defined(__unix__) || defined(__linux__) // lint-ok: POSIX O_NOATIME, posix_fadvise and pread
 #include <fcntl.h>                         // lint-ok: open, O_RDONLY, O_CLOEXEC, O_NOATIME, posix_fadvise
 #include <sys/stat.h>                      // lint-ok: fstat
 #include <unistd.h>                        // lint-ok: pread, close
#endif

namespace services::library
{
namespace
{
using base::Result;

constexpr int kMaxChunks = 4096; // a walk never visits more chunks than this
constexpr double kMinRate = 1000, kMaxRate = 768000;
constexpr int kMaxMarkers = 64;
// Float files may exceed full scale; anything beyond +24 dB is damage and is clamped (never inf, never UB on the
// double → float conversion). NaN / inf become 0.
constexpr float kMaxFloatSample = 16.0f;

std::uint32_t le32(const unsigned char* p) noexcept
{
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
           static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
}
std::uint16_t le16(const unsigned char* p) noexcept { return static_cast<std::uint16_t>(p[0] | p[1] << 8); }
std::uint32_t be32(const unsigned char* p) noexcept
{
    return static_cast<std::uint32_t>(p[3]) | static_cast<std::uint32_t>(p[2]) << 8 |
           static_cast<std::uint32_t>(p[1]) << 16 | static_cast<std::uint32_t>(p[0]) << 24;
}
std::uint16_t be16(const unsigned char* p) noexcept { return static_cast<std::uint16_t>(p[1] | p[0] << 8); }
bool tagIs(const unsigned char* p, const char* tag) noexcept { return std::memcmp(p, tag, 4) == 0; }

Result<AudioFileInfo> damaged(const char* detail) { return Result<AudioFileInfo>::failure("Damaged file", detail); }
Result<AudioFileInfo> unsupported(const char* detail)
{
    return Result<AudioFileInfo>::failure("Unsupported format (or copy-protected)", detail);
}

bool readAt(ByteSource& s, std::int64_t at, void* dst, std::int64_t n)
{
    return n >= 0 && s.read(at, dst, static_cast<std::size_t>(n)) == static_cast<std::size_t>(n);
}

// IEEE 754 80-bit extended (AIFF COMM sample rate), big-endian.
double extended80(const unsigned char* p) noexcept
{
    const int exponent = ((p[0] & 0x7F) << 8) | p[1];
    std::uint64_t mantissa = 0;
    for (int i = 0; i < 8; ++i)
        mantissa = mantissa << 8 | p[2 + i];
    if (exponent == 0 && mantissa == 0)
        return 0;
    if (exponent == 0x7FFF)
        return 0; // inf / NaN: refused by the rate check
    const double v = std::ldexp(static_cast<double>(mantissa), exponent - 16383 - 63);
    return (p[0] & 0x80) != 0 ? -v : v;
}

Result<AudioFileInfo> finish(AudioFileInfo info, std::int64_t declaredFrames)
{
    if (info.channels < 1 || info.channels > kMaxFileChannels)
        return damaged("channel count");
    if (! (info.sampleRate >= kMinRate && info.sampleRate <= kMaxRate))
        return damaged("sample rate");
    if (info.bytesPerFrame <= 0)
        return damaged("frame size");
    const std::int64_t present = info.dataBytes / info.bytesPerFrame;
    info.frames = declaredFrames >= 0 && declaredFrames < present ? declaredFrames : present;
    info.truncated = info.truncated || declaredFrames > present;
    if (info.loopStart && info.loopEnd &&
        ! (*info.loopStart >= 0 && *info.loopStart < *info.loopEnd && *info.loopEnd <= info.frames))
        info.loopStart.reset(), info.loopEnd.reset();
    return info;
}

Result<AudioFileInfo> probeWav(ByteSource& s, std::int64_t fileSize)
{
    AudioFileInfo info;
    info.container = AudioContainer::Wav;
    bool haveFmt = false, haveData = false;
    std::int64_t pos = 12;
    for (int chunk = 0; chunk < kMaxChunks && pos + 8 <= fileSize; ++chunk)
    {
        unsigned char h[8];
        if (! readAt(s, pos, h, 8))
            break;
        const std::int64_t size = le32(h + 4);
        const std::int64_t body = pos + 8;
        const std::int64_t avail = std::min<std::int64_t>(size, fileSize - body);
        if (tagIs(h, "fmt "))
        {
            unsigned char f[40] {};
            if (avail < 16) // lint-ok: the fmt chunk's minimum size in bytes
                return damaged("fmt chunk too short");
            if (! readAt(s, body, f, std::min<std::int64_t>(avail, 40)))
                return damaged("fmt chunk");
            int tag = le16(f);
            const int channels = le16(f + 2);
            const std::uint32_t rate = le32(f + 4);
            const int blockAlign = le16(f + 12);
            const int bits = le16(f + 14);
            if (tag == 0xFFFE)
            {
                if (avail < 40)
                    return damaged("extensible fmt too short");
                tag = le16(f + 24); // SubFormat GUID, first two bytes
            }
            if (channels < 1 || channels > kMaxFileChannels || blockAlign <= 0 || blockAlign % channels != 0)
                return damaged("fmt layout");
            const int bytes = blockAlign / channels;
            if (tag == 1)
            {
                if (bytes < 1 || bytes > 4 || bits < 1 || bits > bytes * 8)
                    return unsupported("PCM sample size");
                info.encoding = bytes == 1   ? PcmEncoding::U8
                                : bytes == 2 ? PcmEncoding::S16
                                : bytes == 3 ? PcmEncoding::S24
                                             : PcmEncoding::S32;
            }
            else if (tag == 3)
            {
                if (bytes != 4 && bytes != 8)
                    return unsupported("float sample size");
                info.encoding = bytes == 4 ? PcmEncoding::F32 : PcmEncoding::F64;
            }
            else
                return unsupported("WAV format tag");
            info.channels = channels;
            info.sampleRate = rate;
            info.bitsPerSample = bytes * 8;
            info.bytesPerFrame = blockAlign;
            haveFmt = true;
        }
        else if (tagIs(h, "data"))
        {
            if (! haveData)
            {
                info.dataOffset = body;
                // A streamed WAV may carry 0 or 0xFFFFFFFF; a short file a size beyond its end: the data runs to EOF.
                const bool open = size == 0 || size == 0xFFFFFFFFLL;
                info.dataBytes = open ? fileSize - body : avail;
                info.truncated = ! open && size > avail;
                haveData = true;
            }
        }
        else if (tagIs(h, "smpl") && avail >= 36 + 24)
        {
            unsigned char m[36 + 24];
            if (readAt(s, body, m, sizeof m) && le32(m + 28) > 0)
            {
                info.loopStart = le32(m + 36 + 8);
                info.loopEnd = static_cast<std::int64_t>(le32(m + 36 + 12)) + 1; // smpl end is inclusive
            }
        }
        if (size == 0xFFFFFFFFLL || (tagIs(h, "data") && size == 0))
            break; // open-ended data: nothing follows
        pos = body + size + (size & 1);
    }
    if (! haveFmt)
        return damaged("no fmt chunk");
    if (! haveData)
        return damaged("no data chunk");
    return finish(info, -1);
}

// AIFC compression type → encoding and byte size; false = refused.
bool aifcCoding(const unsigned char* t, int& bytes, AudioFileInfo& info)
{
    const bool integer = tagIs(t, "NONE") || tagIs(t, "twos") || tagIs(t, "sowt");
    if (integer)
    {
        info.bigEndian = ! tagIs(t, "sowt");
        return bytes <= 4;
    }
    if (tagIs(t, "fl32") || tagIs(t, "FL32"))
        info.encoding = PcmEncoding::F32, bytes = 4;
    else if (tagIs(t, "fl64") || tagIs(t, "FL64"))
        info.encoding = PcmEncoding::F64, bytes = 8;
    else if (tagIs(t, "in24"))
        info.encoding = PcmEncoding::S24, bytes = 3;
    else if (tagIs(t, "in32"))
        info.encoding = PcmEncoding::S32, bytes = 4;
    else if (tagIs(t, "raw "))
        info.encoding = PcmEncoding::U8, bytes = 1;
    else
        return false;
    return true;
}

Result<AudioFileInfo> probeAiff(ByteSource& s, std::int64_t fileSize, bool aifc)
{
    AudioFileInfo info;
    info.container = AudioContainer::Aiff;
    info.bigEndian = true;
    bool haveComm = false, haveData = false;
    std::int64_t declaredFrames = -1;
    struct Marker
    {
        std::uint16_t id;
        std::uint32_t pos;
    };
    Marker markers[kMaxMarkers];
    int markerCount = 0;
    int sustainBegin = -1, sustainEnd = -1;
    std::int64_t pos = 12;
    for (int chunk = 0; chunk < kMaxChunks && pos + 8 <= fileSize; ++chunk)
    {
        unsigned char h[8];
        if (! readAt(s, pos, h, 8))
            break;
        const std::int64_t size = be32(h + 4);
        const std::int64_t body = pos + 8;
        const std::int64_t avail = std::min<std::int64_t>(size, fileSize - body);
        if (tagIs(h, "COMM"))
        {
            unsigned char c[22] {};
            if (avail < 18 || ! readAt(s, body, c, std::min<std::int64_t>(avail, 22)))
                return damaged("COMM chunk");
            const int channels = be16(c);
            declaredFrames = be32(c + 2);
            const int bits = be16(c + 6);
            const double rate = extended80(c + 8);
            if (channels < 1 || channels > kMaxFileChannels || bits < 1 || bits > 64)
                return damaged("COMM layout");
            int bytes = (bits + 7) / 8;
            info.encoding = bytes == 1   ? PcmEncoding::S8
                            : bytes == 2 ? PcmEncoding::S16
                            : bytes == 3 ? PcmEncoding::S24
                                         : PcmEncoding::S32;
            if (bytes > 4 && ! aifc)
                return unsupported("AIFF sample size");
            if (aifc)
            {
                if (avail < 22)
                    return damaged("AIFC COMM too short");
                if (! aifcCoding(c + 18, bytes, info))
                    return unsupported("AIFC compression");
            }
            info.channels = channels;
            info.sampleRate = rate;
            info.bitsPerSample = bytes * 8;
            info.bytesPerFrame = bytes * channels;
            haveComm = true;
        }
        else if (tagIs(h, "SSND") && ! haveData)
        {
            unsigned char o[8];
            if (avail < 8 || ! readAt(s, body, o, 8))
                return damaged("SSND chunk");
            const std::int64_t offset = be32(o);
            if (offset > avail - 8)
                return damaged("SSND offset");
            info.dataOffset = body + 8 + offset;
            info.dataBytes = avail - 8 - offset;
            info.truncated = size > avail;
            haveData = true;
        }
        else if (tagIs(h, "MARK") && avail >= 2)
        {
            unsigned char n[2];
            if (readAt(s, body, n, 2))
            {
                const int count = be16(n);
                std::int64_t at = body + 2;
                const std::int64_t end = body + avail;
                for (int i = 0; i < count && markerCount < kMaxMarkers && at + 7 <= end; ++i)
                {
                    unsigned char m[7];
                    if (! readAt(s, at, m, 7))
                        break;
                    const int nameLen = m[6]; // lint-ok: byte offset of the marker name length
                    markers[markerCount++] = {be16(m), be32(m + 2)};
                    at += 6 + ((1 + nameLen + 1) & ~1); // id, position, pstring padded to even
                }
            }
        }
        else if (tagIs(h, "INST") && avail >= 20)
        {
            unsigned char in[20];
            if (readAt(s, body, in, 20) && be16(in + 8) != 0) // sustainLoop.playMode != NoLooping
            {
                sustainBegin = be16(in + 10);
                sustainEnd = be16(in + 12);
            }
        }
        pos = body + size + (size & 1);
    }
    if (! haveComm)
        return damaged("no COMM chunk");
    if (! haveData)
    {
        if (declaredFrames != 0)
            return damaged("no SSND chunk");
        info.dataOffset = 0, info.dataBytes = 0;
    }
    for (int i = 0; i < markerCount; ++i)
    {
        if (markers[i].id == sustainBegin)
            info.loopStart = markers[i].pos;
        if (markers[i].id == sustainEnd)
            info.loopEnd = markers[i].pos;
    }
    return finish(info, declaredFrames);
}

template <typename Load>
void convertWith(const unsigned char* src, int bps, int srcChannels, std::int64_t frames, float* const* out,
                 int outChannels, Load load) noexcept
{
    const int frameBytes = bps * srcChannels;
    if (srcChannels <= 2)
    {
        for (int c = 0; c < outChannels; ++c)
        {
            float* dst = out[c];
            const unsigned char* p = src + c * bps;
            for (std::int64_t i = 0; i < frames; ++i, p += frameBytes)
                dst[i] = load(p);
        }
        return;
    }
    const int evens = (srcChannels + 1) / 2, odds = srcChannels / 2;
    const float ge = 1.0f / static_cast<float>(evens), go = 1.0f / static_cast<float>(odds);
    for (std::int64_t i = 0; i < frames; ++i)
    {
        const unsigned char* p = src + i * frameBytes;
        float l = 0, r = 0;
        for (int c = 0; c < srcChannels; ++c, p += bps)
            (c % 2 == 0 ? l : r) += load(p);
        out[0][i] = l * ge;
        if (outChannels > 1)
            out[1][i] = r * go;
    }
}

// The common 16-bit little-endian mono / stereo case, a loop the compiler vectorises.
void s16le(const unsigned char* src, int srcChannels, std::int64_t frames, float* const* out) noexcept
{
    constexpr float k = 1.0f / 32768.0f;
    if (srcChannels == 1)
    {
        float* d = out[0];
        for (std::int64_t i = 0; i < frames; ++i)
        {
            std::int16_t v;
            std::memcpy(&v, src + 2 * i, 2);
            d[i] = static_cast<float>(v) * k;
        }
        return;
    }
    float* l = out[0];
    float* r = out[1];
    for (std::int64_t i = 0; i < frames; ++i)
    {
        std::int16_t v[2];
        std::memcpy(v, src + 4 * i, 4);
        l[i] = static_cast<float>(v[0]) * k;
        r[i] = static_cast<float>(v[1]) * k;
    }
}
void s16leTo16(const unsigned char* src, int srcChannels, std::int64_t frames, std::int16_t* const* out,
               int outChannels) noexcept
{
    if (srcChannels == 1)
    {
        std::int16_t* d = out[0];
        for (std::int64_t i = 0; i < frames; ++i)
        {
            std::int16_t v;
            std::memcpy(&v, src + 2 * i, 2);
            d[i] = v;
        }
        return;
    }
    std::int16_t* l = out[0];
    std::int16_t* r = outChannels > 1 ? out[1] : nullptr;
    for (std::int64_t i = 0; i < frames; ++i)
    {
        std::int16_t v[2];
        std::memcpy(v, src + 4 * i, 4);
        l[i] = v[0];
        if (r != nullptr)
            r[i] = v[1];
    }
}

template <typename Load>
void convert16With(const unsigned char* src, int bps, int srcChannels, std::int64_t frames, std::int16_t* const* out,
                   int outChannels, Load load) noexcept
{
    const int frameBytes = bps * srcChannels;
    if (srcChannels <= 2)
    {
        for (int c = 0; c < outChannels; ++c)
        {
            std::int16_t* dst = out[c];
            const unsigned char* p = src + c * bps;
            for (std::int64_t i = 0; i < frames; ++i, p += frameBytes)
                dst[i] = load(p);
        }
        return;
    }
    const int evens = (srcChannels + 1) / 2, odds = srcChannels / 2;
    for (std::int64_t i = 0; i < frames; ++i)
    {
        const unsigned char* p = src + i * frameBytes;
        std::int32_t l = 0, r = 0;
        for (int c = 0; c < srcChannels; ++c, p += bps)
            (c % 2 == 0 ? l : r) += load(p);
        out[0][i] = static_cast<std::int16_t>(l / evens);
        if (outChannels > 1)
            out[1][i] = static_cast<std::int16_t>(r / odds);
    }
}
#if defined(__unix__) || defined(__linux__) // lint-ok: POSIX pread helper
std::size_t preadAll(int fd, void* dst, std::size_t n, std::int64_t offset) noexcept
{
    if (fd < 0 || dst == nullptr || offset < 0 || n == 0)
        return 0;
    auto* out = static_cast<unsigned char*>(dst);
    std::size_t total = 0;
    while (total < n)
    {
        const std::int64_t at = offset + static_cast<std::int64_t>(total);
        if (at < 0 || at > static_cast<std::int64_t>(std::numeric_limits<off_t>::max()))
            break;
        const ssize_t r = ::pread(fd, out + total, n - total, static_cast<off_t>(at));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        total += static_cast<std::size_t>(r);
    }
    return total;
}
#endif
} // namespace

std::size_t MemorySource::read(std::int64_t offset, void* dst, std::size_t n) noexcept
{
    if (offset < 0 || offset >= size())
        return 0;
    const std::size_t take = std::min(n, bytes_.size() - static_cast<std::size_t>(offset));
    std::memcpy(dst, bytes_.data() + offset, take);
    return take;
}

FileSource::~FileSource()
{
#if defined(__unix__) || defined(__linux__) // lint-ok: close POSIX native fd
    if (fd_ >= 0)
    {
        ::close(fd_);
        fd_ = -1;
    }
#endif
}

base::Result<std::unique_ptr<FileSource>> FileSource::open(const std::filesystem::path& file, AccessHint hint)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec || ! std::filesystem::is_regular_file(file, ec))
        return base::Error {"File not found", file.string()};
    std::unique_ptr<FileSource> f(new FileSource());
#if defined(__unix__) || defined(__linux__) // lint-ok: POSIX O_NOATIME + posix_fadvise open
    const int baseFlags = O_RDONLY | O_CLOEXEC;
 #ifdef O_NOATIME
    int fd = ::open(file.c_str(), baseFlags | O_NOATIME);
    if (fd < 0 && errno == EPERM)
        fd = ::open(file.c_str(), baseFlags);
 #else
    int fd = ::open(file.c_str(), baseFlags);
 #endif
    if (fd < 0)
        return base::Error {"Cannot read the file", file.string()};
    f->fd_ = fd;
    struct stat st {};
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0)
        f->size_ = static_cast<std::int64_t>(st.st_size);
    else
        f->size_ = static_cast<std::int64_t>(size);
 #if defined(POSIX_FADV_SEQUENTIAL)
    if (hint == AccessHint::Sequential)
        (void) ::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
 #else
    (void) hint;
 #endif
    const std::size_t wantHead =
        static_cast<std::size_t>(std::min<std::int64_t>(static_cast<std::int64_t>(kHeadBytes), f->size_));
    f->headLen_ = preadAll(fd, f->head_, wantHead, 0);
    return f;
#else
    (void) hint;
    f->in_.open(file, std::ios::binary);
    if (! f->in_)
        return base::Error {"Cannot read the file", file.string()};
    f->size_ = static_cast<std::int64_t>(size);
    f->in_.read(reinterpret_cast<char*>(f->head_), static_cast<std::streamsize>(kHeadBytes));
    f->headLen_ = static_cast<std::size_t>(std::max<std::streamsize>(0, f->in_.gcount()));
    f->in_.clear();
    return f;
#endif
}

std::size_t FileSource::read(std::int64_t offset, void* dst, std::size_t n) noexcept
{
    if (offset < 0 || offset >= size_ || n == 0 || dst == nullptr)
        return 0;
    const std::uint64_t rem = static_cast<std::uint64_t>(size_ - offset);
    const std::size_t avail = static_cast<std::size_t>(std::min<std::uint64_t>(n, rem));
    if (static_cast<std::uint64_t>(offset) + avail <= headLen_)
    {
        std::memcpy(dst, head_ + offset, avail);
        return avail;
    }
#if defined(__unix__) || defined(__linux__) // lint-ok: POSIX thread-safe pread
    return preadAll(fd_, dst, avail, offset);
#else
    in_.clear();
    in_.seekg(static_cast<std::streamoff>(offset));
    if (! in_)
        return 0;
    in_.read(static_cast<char*>(dst), static_cast<std::streamsize>(avail));
    const auto got = in_.gcount();
    in_.clear();
    return got > 0 ? static_cast<std::size_t>(got) : 0;
#endif
}

void FileSource::releaseCache() noexcept
{
#if (defined(__unix__) || defined(__linux__)) && defined(POSIX_FADV_DONTNEED) // lint-ok: POSIX posix_fadvise cache drop
    if (fd_ >= 0)
        (void) ::posix_fadvise(fd_, 0, 0, POSIX_FADV_DONTNEED);
#endif
}

int bytesPerSample(PcmEncoding e) noexcept
{
    switch (e)
    {
    case PcmEncoding::U8:
    case PcmEncoding::S8:
        return 1;
    case PcmEncoding::S16:
        return 2;
    case PcmEncoding::S24:
        return 3;
    case PcmEncoding::S32:
    case PcmEncoding::F32:
        return 4;
    case PcmEncoding::F64:
        return 8;
    }
    return 0;
}

base::Result<AudioFileInfo> probeAudio(ByteSource& s)
{
    const std::int64_t fileSize = s.size();
    unsigned char h[12];
    if (fileSize < 12 || ! readAt(s, 0, h, 12))
        return damaged("shorter than a header");
    if (tagIs(h, "RIFF") && tagIs(h + 8, "WAVE"))
        return probeWav(s, fileSize);
    if (tagIs(h, "FORM") && (tagIs(h + 8, "AIFF") || tagIs(h + 8, "AIFC")))
        return probeAiff(s, fileSize, tagIs(h + 8, "AIFC"));
    if (tagIs(h, "fLaC"))
        return probeFlac(s);
    if (tagIs(h, "RIFX") || tagIs(h, "RF64"))
        return unsupported("RIFX/RF64");
    return unsupported("not a WAV, AIFF or FLAC file");
}

base::Result<AudioFileInfo> probeAudioFile(const std::filesystem::path& file)
{
    auto source = FileSource::open(file);
    if (! source)
        return source.error();
    return probeAudio(*source.value());
}

bool isAudioFileName(std::string_view name) noexcept
{
    if (name.empty() || name.front() == '.')
        return false;
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos)
        return false;
    std::string ext(name.substr(dot + 1));
    for (auto& c : ext)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == "wav" || ext == "wave" || ext == "aif" || ext == "aiff" || ext == "aifc" || ext == "flac";
}

void convertPcm(const unsigned char* src, PcmEncoding enc, bool be, int srcChannels, std::int64_t frames,
                float* const* out, int outChannels) noexcept
{
    if (frames <= 0)
        return;
    const int bps = bytesPerSample(enc);
    if (enc == PcmEncoding::S16 && ! be && srcChannels <= 2)
        return s16le(src, srcChannels, frames, out);
    switch (enc)
    {
    case PcmEncoding::U8:
        return convertWith(src, bps, srcChannels, frames, out, outChannels, [](const unsigned char* p)
                           { return (static_cast<float>(p[0]) - 128.0f) * (1.0f / 128.0f); });
    case PcmEncoding::S8:
        return convertWith(src, bps, srcChannels, frames, out, outChannels, [](const unsigned char* p)
                           { return static_cast<float>(static_cast<std::int8_t>(p[0])) * (1.0f / 128.0f); });
    case PcmEncoding::S16:
        return convertWith(src, bps, srcChannels, frames, out, outChannels,
                           [be](const unsigned char* p)
                           {
                               const auto v = static_cast<std::int16_t>(be ? be16(p) : le16(p));
                               return static_cast<float>(v) * (1.0f / 32768.0f);
                           });
    case PcmEncoding::S24:
        return convertWith(
            src, bps, srcChannels, frames, out, outChannels,
            [be](const unsigned char* p)
            {
                const std::uint32_t u =
                    be ? (std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8)
                       : (std::uint32_t(p[2]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[0]) << 8);
                return static_cast<float>(static_cast<std::int32_t>(u)) * (1.0f / 2147483648.0f);
            });
    case PcmEncoding::S32:
        return convertWith(src, bps, srcChannels, frames, out, outChannels,
                           [be](const unsigned char* p)
                           {
                               const std::uint32_t u = be ? be32(p) : le32(p);
                               return static_cast<float>(static_cast<double>(static_cast<std::int32_t>(u)) *
                                                         (1.0 / 2147483648.0));
                           });
    case PcmEncoding::F32:
        return convertWith(src, bps, srcChannels, frames, out, outChannels,
                           [be](const unsigned char* p)
                           {
                               const std::uint32_t u = be ? be32(p) : le32(p);
                               float f;
                               std::memcpy(&f, &u, 4);
                               return std::isfinite(f) ? std::clamp(f, -kMaxFloatSample, kMaxFloatSample) : 0.0f;
                           });
    case PcmEncoding::F64:
        return convertWith(src, bps, srcChannels, frames, out, outChannels,
                           [be](const unsigned char* p)
                           {
                               std::uint64_t u = 0;
                               for (int i = 0; i < 8; ++i)
                                   u |= static_cast<std::uint64_t>(p[be ? i : 7 - i]) << (56 - 8 * i);
                               double d;
                               std::memcpy(&d, &u, 8);
                               return std::isfinite(d) ? static_cast<float>(std::clamp(
                                                             d, -static_cast<double>(kMaxFloatSample), static_cast<double>(kMaxFloatSample)))
                                                       : 0.0f;
                           });
    }
}

void convertPcm16(const unsigned char* src, PcmEncoding enc, bool be, int srcChannels, std::int64_t frames,
                  std::int16_t* const* out, int outChannels) noexcept
{
    if (frames <= 0 || srcChannels < 1 || outChannels < 1)
        return;
    const int bps = bytesPerSample(enc);
    if (enc == PcmEncoding::S16 && ! be && srcChannels <= 2)
        return s16leTo16(src, srcChannels, frames, out, outChannels);
    switch (enc)
    {
    case PcmEncoding::U8:
        return convert16With(src, bps, srcChannels, frames, out, outChannels, [](const unsigned char* p)
                             { return static_cast<std::int16_t>((static_cast<int>(p[0]) - 128) * 256); });
    case PcmEncoding::S8:
        return convert16With(src, bps, srcChannels, frames, out, outChannels, [](const unsigned char* p)
                             { return static_cast<std::int16_t>(static_cast<int>(static_cast<std::int8_t>(p[0])) * 256); });
    case PcmEncoding::S16:
        return convert16With(src, bps, srcChannels, frames, out, outChannels,
                             [be](const unsigned char* p)
                             { return static_cast<std::int16_t>(be ? be16(p) : le16(p)); });
    default: break;
    }
}
} // namespace services::library
