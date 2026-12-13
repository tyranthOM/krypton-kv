#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <compressapi.h>
#include <io.h>
#include <fcntl.h>
#include <future>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace krypton {
namespace fs = std::filesystem;
using Row = std::pair<std::string, std::string>;
using Batch = std::vector<Row>;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
inline void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
inline u32 crc32(std::string_view bytes) {
    static const auto table = [] {
        std::array<std::array<u32,256>,8> t{};
        for (u32 i = 0; i < 256; ++i) {
            u32 n = i;
            for (int j = 0; j < 8; ++j) n = (n >> 1) ^ ((0u - (n & 1)) & 0xedb88320u);
            t[0][i] = n;
        }
        for (size_t j=1;j<8;++j) for (size_t i=0;i<256;++i) {
            u32 n=t[j-1][i];
            t[j][i]=(n>>8)^t[0][n&255];
        }
        return t;
    }();
    u32 crc = ~0u;
    // Windows x64 uses little-endian words. memcpy also supports unaligned input.
    while (bytes.size()>=8) {
        u32 a,b;
        std::memcpy(&a,bytes.data(),4);
        std::memcpy(&b,bytes.data()+4,4);
        a ^= crc;
        crc=table[7][a&255]^table[6][(a>>8)&255]^table[5][(a>>16)&255]^table[4][a>>24]
           ^table[3][b&255]^table[2][(b>>8)&255]^table[1][(b>>16)&255]^table[0][b>>24];
        bytes.remove_prefix(8);
    }
    for (unsigned char c : bytes) crc = table[0][(crc ^ c) & 255] ^ (crc >> 8);
    return ~crc;
}
inline void pack(std::string& s, u32 n) {
    s.append(reinterpret_cast<const char*>(&n),4);
}
inline u32 unpack(std::string_view s, size_t pos) {
    require(pos <= s.size() && s.size()-pos >= 4, "missing integer");
    u32 n = 0;
    for (int i = 0; i < 4; ++i) n |= u32(static_cast<unsigned char>(s[pos+i])) << (8*i);
    return n;
}
constexpr size_t frame_limit = 64u << 20;
inline void encode_row(std::string& s, const Row& row) {
    auto& [k,v] = row;
    require(k.size() <= frame_limit && v.size() <= frame_limit &&
            s.size()+8+k.size()+v.size() <= frame_limit, "batch exceeds 64 MiB");
    pack(s, static_cast<u32>(k.size()));
    pack(s, static_cast<u32>(v.size()));
    s += k;
    s += v;
}
inline Row decode_row(std::string_view s, size_t& pos) {
    size_t k = unpack(s,pos), v = unpack(s,pos+4);
    pos += 8;
    require(k <= s.size()-pos && v <= s.size()-pos-k, "invalid row lengths");
    Row row{s.substr(pos,k), s.substr(pos+k,v)};
    pos += k+v;
    return row;
}
using File = std::unique_ptr<FILE, decltype(&std::fclose)>;
inline File open(const fs::path& path, const wchar_t* mode) {
    bool append=mode[0]==L'a', read=mode[0]==L'r', update=mode[1]==L'+';
    DWORD access=(read || update?GENERIC_READ:0) | (!read || update?GENERIC_WRITE:0);
    HANDLE h=CreateFileW(path.c_str(),access,FILE_SHARE_READ,nullptr,
                         (append||read)?OPEN_EXISTING:CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (append && h==INVALID_HANDLE_VALUE && GetLastError()==ERROR_FILE_NOT_FOUND)
        h=CreateFileW(path.c_str(),access,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    require(h!=INVALID_HANDLE_VALUE,"file open failed");
    int flags=_O_BINARY | (update?_O_RDWR:read?_O_RDONLY:_O_WRONLY);
    int fd=_open_osfhandle(reinterpret_cast<intptr_t>(h),flags);
    if (fd<0) { CloseHandle(h); throw std::runtime_error("cannot attach file descriptor"); }
    File f(_wfdopen(fd,mode),std::fclose);
    if (!f) { _close(fd); throw std::runtime_error("cannot attach stream"); }
    return f;
}
inline void sync(FILE* f) {
    require(std::fflush(f)==0 && _commit(_fileno(f))==0, "durable flush failed");
}
inline void seek(FILE* f, long long pos) {
    require(_fseeki64(f,pos,SEEK_SET)==0, "seek failed");
}
inline long long tell(FILE* f) {
    auto n = _ftelli64(f);
    require(n >= 0, "tell failed");
    return n;
}
inline void truncate_at(FILE* f, long long pos) {
    seek(f,pos);
    require(_chsize_s(_fileno(f),pos)==0, "truncate failed");
    sync(f);
}
inline void write_frame(FILE* f, const std::string& data, std::string header="KKV1") {
    pack(header,static_cast<u32>(data.size()));
    pack(header,crc32(data));
    pack(header,crc32(header));
    require(fwrite(header.data(),1,16,f)==16 && fwrite(data.data(),1,data.size(),f)==data.size(),
            "frame write failed");
}
// Only an incomplete last WAL frame can be discarded. Complete bad frames fail closed.
inline bool read_frame(FILE* f, std::string& data, bool* torn=nullptr,bool* compressed=nullptr) {
    char h[16];
    size_t n = fread(h,1,sizeof h,f);
    auto short_read = [&] {
        require(!ferror(f) && feof(f), "file read failed");
        if (torn) *torn=true;
        else throw std::runtime_error("truncated table");
        return false;
    };
    if (n==0 && feof(f) && !ferror(f)) return false;
    if (n!=16) return short_read();
    std::string_view header(h,16);
    bool packed=compressed && header.substr(0,4)=="KKZ1";
    if (compressed) *compressed=packed;
    require((packed || header.substr(0,4)=="KKV1") && crc32(header.substr(0,12))==unpack(header,12),
            "corrupt frame header");
    size_t len = unpack(header,4);
    require(len<=frame_limit, "invalid frame size");
    data.resize(len);
    if (fread(data.data(),1,len,f)!=len) return short_read();
    require(crc32(data)==unpack(header,8), "frame checksum mismatch");
    return true;
}

class WalCodec {
    COMPRESSOR_HANDLE encoder=nullptr;
    DECOMPRESSOR_HANDLE decoder=nullptr;
    std::string scratch;
public:
    ~WalCodec() {
        if (encoder) CloseCompressor(encoder);
        if (decoder) CloseDecompressor(decoder);
    }
    void append(FILE* wal,std::string& data) {
        if (data.size()>=4096) {
            if (!encoder) require(CreateCompressor(COMPRESS_ALGORITHM_XPRESS,nullptr,&encoder),
                                  "cannot initialize WAL compressor");
            scratch.resize(data.size());
            size_t written=0;
            if (Compress(encoder,data.data(),data.size(),scratch.data()+4,scratch.size()-4,&written)) {
                u32 raw=static_cast<u32>(data.size());
                std::memcpy(scratch.data(),&raw,4);
                scratch.resize(4+written);
                write_frame(wal,scratch,"KKZ1");
                return;
            }
            require(GetLastError()==ERROR_INSUFFICIENT_BUFFER,"WAL compression failed");
        }
        write_frame(wal,data);
    }
    void expand(std::string& data) {
        auto len=unpack(data,0);
        require(len<=frame_limit && len>=4096,"invalid uncompressed WAL length");
        if (!decoder) require(CreateDecompressor(COMPRESS_ALGORITHM_XPRESS,nullptr,&decoder),
                              "cannot initialize WAL decompressor");
        scratch.resize(len);
        size_t written=0;
        require(Decompress(decoder,data.data()+4,data.size()-4,scratch.data(),len,&written)
                && written==len,"invalid compressed WAL frame");
        data.swap(scratch);
    }
};

class SkipList {
    static constexpr int levels = 16;
    struct Node {
        std::string_view key, value;
        Node** next;
    };
    std::pmr::monotonic_buffer_resource arena;
    std::array<Node*,levels> top{}, tails{};
    Node head{{},{},top.data()};
    size_t count=0;
    std::string_view copy_bytes(std::string_view value) {
        if (value.empty()) return {};
        char* dest=static_cast<char*>(arena.allocate(value.size(),1));
        std::memcpy(dest,value.data(),value.size());
        return {dest,value.size()};
    }
    std::minstd_rand rng{12345};
    Node* locate(std::string_view key, std::array<Node*,levels>* path = nullptr) {
        Node* p = &head;
        for (int i=levels-1; i>=0; --i) {
            while (p->next[i] && p->next[i]->key < key) p=p->next[i];
            if (path) (*path)[i]=p;
        }
        return p->next[0];
    }
public:
    SkipList() { tails.fill(&head); }
    SkipList(const SkipList&) = delete;
    void put(std::string_view key,std::string_view value) {
        std::array<Node*,levels> path;
        bool append=!count || tails[0]->key<key;
        if (!append) {
            Node* p=locate(key,&path);
            if (p && p->key==key) {
                p->value=copy_bytes(value);
                return;
            }
        }
        int h=1;
        while (h<levels && (rng()&1)) ++h;
        auto next=static_cast<Node**>(arena.allocate(sizeof(Node*)*h,alignof(Node*)));
        auto p=new(arena.allocate(sizeof(Node),alignof(Node))) Node{copy_bytes(key),copy_bytes(value),next};
        ++count;
        for (int i=0;i<h;++i) {
            Node* prev=append?tails[i]:path[i];
            p->next[i]=prev->next[i];
            prev->next[i]=p;
            if (!p->next[i]) tails[i]=p;
        }
    }
    size_t size() const { return count; }
    std::optional<std::string> get(const std::string& key) {
        Node* p = locate(key);
        if (p && p->key==key) return std::string(p->value);
        return {};
    }
    template<class F> void each(F fn) const {
        for (auto p=head.next[0]; p; p=p->next[0]) fn(Row{p->key,p->value});
    }
    void clear() { top.fill(nullptr); tails.fill(&head); count=0; arena.release(); }
};

class Bloom {
    std::vector<u64> bits;
    static u64 hash(std::string_view key) {
        u64 h=14695981039346656037ull;
        for (unsigned char c:key) h=(h^c)*1099511628211ull;
        h ^= h>>33; h *= 0xff51afd7ed558ccdull; return h^(h>>33);
    }
public:
    explicit Bloom(size_t count=0):bits(std::min(frame_limit/sizeof(u64),1+count*10/64)) {}
    template<class F> bool probes(std::string_view key,F visit) const {
        u64 h=hash(key), step=(h>>32)|1;
        for (int i=0;i<7;++i,h+=step) if (!visit(h%(64*bits.size()))) return false;
        return true;
    }
    std::string serialize() const {
        return {reinterpret_cast<const char*>(bits.data()),bits.size()*sizeof(u64)};
    }
    void restore(const std::string& data) {
        require(!data.empty() && data.size()%sizeof(u64)==0,"invalid Bloom filter");
        bits.resize(data.size()/sizeof(u64));
        std::memcpy(bits.data(),data.data(),data.size());
    }
    void add(std::string_view k) {
        probes(k,[&](size_t b){ bits[b/64]|=1ull<<(b%64); return true; });
    }
    bool maybe(std::string_view k) const {
        return probes(k,[&](size_t b){ return (bits[b/64]>>(b%64))&1; });
    }
};

struct Table {
    File file;
    std::vector<std::pair<std::string,long long>> index;
    Bloom bloom;
    bool blocked=false;
    long long cached_offset=-1;
    std::string cache;
    std::vector<size_t> starts;
    explicit Table(const fs::path& path):file(open(path,L"rb")) {
        char magic[4];
        require(fread(magic,1,4,file.get())==4,"missing table magic");
        if (std::string_view(magic,4)=="KST2") {
            blocked=true;
            read_blocks();
            return;
        }
        seek(file.get(),0);
        std::string data;
        for (;;) {
            auto offset=tell(file.get());
            require(read_frame(file.get(),data), "missing table footer");
            if (data.empty()) break;
            size_t pos=0;
            auto row=decode_row(data,pos);
            require(pos==data.size() && (index.empty() || index.back().first<row.first),
                    "invalid sorted table");
            index.emplace_back(std::move(row.first),offset);
        }
        require(!read_frame(file.get(),data),"trailing table data");
        bloom=Bloom(index.size());
        for (auto& entry:index) bloom.add(entry.first);
    }
    // Keep one fence key per block. Verify every block during open.
    void read_blocks() {
        long long offset=4;
        std::string data;
        while (true) {
            require(read_frame(file.get(),data),"missing block terminator");
            if (data.empty()) break;
            size_t n=unpack(data,0);
            require(data.size()>=8 && n<=data.size()-8,"invalid block fence");
            std::string key=data.substr(8,n);
            require(index.empty() || index.back().first<key,"unordered block fences");
            index.emplace_back(std::move(key),offset);
            offset+=16+data.size();
        }
        require(read_frame(file.get(),data),"missing Bloom filter");
        bloom.restore(data);
        require(!read_frame(file.get(),data),"trailing table data");
    }
    template<class F> void each(F visit) {
        seek(file.get(),blocked?4:0);
        std::string data;
        for (;;) {
            require(read_frame(file.get(),data),"missing table terminator");
            if (data.empty()) break;
            size_t pos=0;
            while (pos<data.size()) visit(decode_row(data,pos));
        }
    }
    std::optional<std::string> block_get(const std::string& key) {
        auto it=std::upper_bound(index.begin(),index.end(),key,
            [](const auto& k,const auto& entry){return k<entry.first;});
        if (it==index.begin()) return {};
        auto offset=std::prev(it)->second;
        if (cached_offset!=offset) {
            cached_offset=-1;
            seek(file.get(),offset);
            require(read_frame(file.get(),cache),"missing block");
            starts.clear();
            size_t pos=0;
            while (pos<cache.size()) {
                starts.push_back(pos);
                size_t k=unpack(cache,pos),v=unpack(cache,pos+4);
                pos+=8;
                require(k<=cache.size()-pos && v<=cache.size()-pos-k,"invalid block row");
                pos+=k+v;
            }
            cached_offset=offset;
        }
        auto key_at=[&](size_t p){return std::string_view(cache).substr(p+8,unpack(cache,p));};
        auto row=std::lower_bound(starts.begin(),starts.end(),key,
            [&](size_t p,const auto& k){return key_at(p)<k;});
        if (row==starts.end() || key_at(*row)!=key) return {};
        size_t p=*row;
        return cache.substr(p+8+key.size(),unpack(cache,p+4));
    }
    std::optional<std::string> get(const std::string& key) {
        if (!bloom.maybe(key)) return {};
        if (blocked) return block_get(key);
        auto it=std::lower_bound(index.begin(),index.end(),key,
            [](const auto& entry,const auto& k){return entry.first<k;});
        if (it==index.end() || it->first!=key) return {};
        seek(file.get(),it->second);
        std::string data;
        require(read_frame(file.get(),data),"missing indexed row");
        size_t pos=0;
        auto row=decode_row(data,pos);
        require(row.first==key && pos==data.size(),"indexed row mismatch");
        return row.second;
    }
};

class Lock {
    HANDLE handle;
public:
    explicit Lock(const fs::path& dir) {
        auto path=dir/L"LOCK";
        auto acquire=[&]{return CreateFileW(path.c_str(),GENERIC_READ,0,nullptr,OPEN_ALWAYS,0,nullptr);};
        handle=acquire();
        if (handle==INVALID_HANDLE_VALUE && GetLastError()==ERROR_PATH_NOT_FOUND) {
            fs::create_directories(dir);
            handle=acquire();
        }
        require(handle!=INVALID_HANDLE_VALUE,"database lock unavailable");
    }
    ~Lock() { CloseHandle(handle); }
};
class Engine {
    fs::path dir;
    Lock lock;
    File wal{nullptr,std::fclose};
    WalCodec codec;
    u64 logical_bytes=0;
    SkipList mem;
    std::map<u64,Table> tables;
    size_t threshold;
    bool failed=false;
    size_t replayed_=0;
    fs::path table_path(u64 id) const { return dir/(std::to_string(id)+".sst"); }
    void publish() {
        bool merge=tables.size()>=7;
        u64 id=tables.empty()?1:tables.rbegin()->first+1;
        auto tmp=dir/"pending.tmp";
        auto out=open(tmp,L"wb");
        require(fwrite("KST2",1,4,out.get())==4,"table magic write failed");
        Bloom filter(mem.size());
        std::string block;
        auto flush_block=[&] {
            if (!block.empty()) write_frame(out.get(),block);
            block.clear();
        };
        auto emit=[&](const Row& row) {
            if (block.size()+8+row.first.size()+row.second.size()>32768) flush_block();
            encode_row(block,row);
            filter.add(row.first);
        };
        if (merge) {
            std::map<std::string,std::string> merged;
            for (auto& [generation,t]:tables) {
                t.each([&](Row row){merged[std::move(row.first)]=std::move(row.second);});
            }
            mem.each([&](const Row& r){merged[r.first]=r.second;});
            filter=Bloom(merged.size());
            for (auto& row:merged) emit(row);
        } else mem.each(emit);
        flush_block();
        write_frame(out.get(),{});
        write_frame(out.get(),filter.serialize());
        sync(out.get());
        out.reset();
        require(MoveFileExW(tmp.c_str(),table_path(id).c_str(),MOVEFILE_WRITE_THROUGH),
                "cannot publish table");
        tables.try_emplace(id,table_path(id));
        truncate_at(wal.get(),0);
        logical_bytes=0;
        mem.clear();
        if (merge) while (tables.begin()->first!=id) {
            auto old=tables.begin()->first;
            tables.erase(tables.begin());
            fs::remove(table_path(old));
        }
    }
    void load_tables() {
        WIN32_FIND_DATAW entry;
        HANDLE search=FindFirstFileW((dir/L"*.sst").c_str(),&entry);
        if (search==INVALID_HANDLE_VALUE) {
            require(GetLastError()==ERROR_FILE_NOT_FOUND,"cannot enumerate tables");
            return;
        }
        struct CloseSearch { HANDLE h; ~CloseSearch(){FindClose(h);} } guard{search};
        do {
            fs::path name=entry.cFileName;
            u64 id=std::stoull(name.stem().wstring());
            require(name==table_path(id).filename(),"invalid table filename");
            tables.try_emplace(id,dir/name);
        } while (FindNextFileW(search,&entry));
        require(GetLastError()==ERROR_NO_MORE_FILES,"table enumeration failed");
    }
    void replay_batch(std::string_view data) {
        require(!data.empty(),"empty WAL batch");
        size_t pos=0;
        while (pos<data.size()) {
            size_t k=unpack(data,pos),v=unpack(data,pos+4);
            pos+=8;
            require(k<=data.size()-pos && v<=data.size()-pos-k,"invalid WAL row");
            mem.put(data.substr(pos,k),data.substr(pos+k,v));
            pos+=k+v;
            ++replayed_;
        }
    }
    void replay_wal() {
        wal=open(dir/L"active.wal",L"a+b");
        seek(wal.get(),0);
        std::string data;
        long long offset=0;
        bool torn=false;
        bool compressed=false;
        while (read_frame(wal.get(),data,&torn,&compressed)) {
            offset+=16+data.size();
            if (compressed) codec.expand(data);
            logical_bytes+=16+data.size();
            replay_batch(data);
        }
        if (torn) truncate_at(wal.get(),offset);
        else seek(wal.get(),offset);
    }
public:
    explicit Engine(fs::path path,size_t flush_bytes=4u<<20)
        :dir(std::move(path)),lock(dir),threshold(flush_bytes) {
        auto loading=std::async(std::launch::async,[this]{load_tables();});
        replay_wal();
        loading.get();
    }
    size_t replayed() const { return replayed_; }
    void put_batch(const Batch& rows) {
        require(!failed,"reopen after failed write");
        if (rows.empty()) return;
        std::string data;
        for (auto& row:rows) encode_row(data,row);
        try {
            codec.append(wal.get(),data);
            sync(wal.get());
            for (auto& [key,value]:rows) mem.put(key,value);
            logical_bytes+=16+data.size();
            if (logical_bytes>=threshold) publish();
        } catch (...) { failed=true; throw; }
    }
    void put(std::string key,std::string value) {
        put_batch({{std::move(key),std::move(value)}});
    }
    std::optional<std::string> get(const std::string& key) {
        require(!failed,"reopen after failed write");
        if (auto v=mem.get(key)) return v;
        for (auto it=tables.rbegin();it!=tables.rend();++it)
            if (auto v=it->second.get(key)) return v;
        return {};
    }
};
} // namespace krypton
