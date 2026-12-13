#include "krypton.hpp"
#include <iostream>
using namespace krypton;

template<class F> void must_fail(F f) {
    try { f(); } catch (const std::exception&) {return;}
    throw std::runtime_error("expected failure");
}
int main(int argc,char** argv) try {
    require(argc==2 && fs::create_directory(argv[1]),"provide a new temporary test directory");
    fs::path base=argv[1], dir=base/"ledger";
    require(crc32("123456789")==0xcbf43926,"CRC32 reference vector");
    auto packed=base/"packed";
    Batch large;
    for (int i=1200;i>=0;--i)
        large.emplace_back("key"+std::to_string(i),std::string(80,'x')+std::to_string(i));
    { Engine db(packed); db.put("anchor","safe"); }
    auto prefix=fs::file_size(packed/"active.wal");
    { Engine db(packed); db.put_batch(large); }
    {
        auto f=open(packed/"active.wal",L"rb");
        seek(f.get(),prefix);
        char tag[4];
        require(fread(tag,1,4,f.get())==4 && std::string_view(tag,4)=="KKZ1","expected compressed WAL batch");
    }
    {
        Engine db(packed);
        for (const auto& [k,v]:large) require(db.get(k)==v,"compressed replay");
    }
    fs::resize_file(packed/"active.wal",fs::file_size(packed/"active.wal")-1);
    {
        Engine db(packed,1);
        require(db.get("anchor")=="safe" && !db.get("key0") &&
                fs::file_size(packed/"active.wal")==prefix,"torn compressed batch");
        db.put_batch(large);
    }
    {
        Engine db(packed);
        for (const auto& [k,v]:large) require(db.get(k)==v,"cross-block lookup");
    }
    for (long long pos:{32LL,static_cast<long long>(fs::file_size(packed/"1.sst"))-1}) {
        auto flip=[&] {
            auto f=open(packed/"1.sst",L"r+b");
            seek(f.get(),pos);
            int c=fgetc(f.get());
            seek(f.get(),pos);
            fputc(c^1,f.get());
        };
        flip();
        must_fail([&]{Engine db(packed);});
        flip();
    }
    auto legacy=base/"legacy";
    fs::create_directory(legacy);
    {
        auto f=open(legacy/"1.sst",L"wb");
        std::string data;
        encode_row(data,{"old","value"});
        write_frame(f.get(),data);
        write_frame(f.get(),{});
    }
    {
        Engine db(legacy,1);
        require(db.get("old")=="value","legacy table lookup");
        for (int i=0;i<8;++i) db.put("new",std::to_string(i));
    }
    { Engine db(legacy); require(db.get("old")=="value" && db.get("new")=="7","mixed format compaction"); }
    {
        Engine db(dir,1);
        must_fail([&]{Engine other(dir);});
        for (int i=0;i<17;++i) {
            db.put_batch({{"balance",std::to_string(i)},{"entry"+std::to_string(i),"posted"}});
        }
        require(db.get("balance")=="16","latest value");
    }
    {
        Engine db(dir);
        require(db.get("balance")=="16" && !db.get("unknown"),"disk lookup");
        for (int i=0;i<17;++i) require(db.get("entry"+std::to_string(i))=="posted","compaction loss");
        db.put_batch({{"balance","17"},{"",""},{std::string("a\0b",3),std::string("v\0",2)}});
    }
    auto wal=dir/"active.wal";
    auto good_size=fs::file_size(wal);
    { Engine db(dir); db.put_batch({{"balance","18"},{"new","x"}}); }
    auto original=base/"full.wal";
    fs::copy_file(wal,original);
    for (auto n=good_size+1;n<fs::file_size(original);++n) {
        fs::copy_file(original,wal,fs::copy_options::overwrite_existing);
        fs::resize_file(wal,n);
        Engine db(dir);
        require(db.get("balance")=="17" && !db.get("new") && db.get("")=="" &&
                db.get(std::string("a\0b",3))==std::string("v\0",2),"partial batch visible");
        require(fs::file_size(wal)==good_size,"tail repair");
        db.put("after","repair");
    }
    { Engine db(dir); require(db.get("after")=="repair","append after repair"); }
    for (auto offset:{good_size+4,good_size+18}) {
        fs::copy_file(original,wal,fs::copy_options::overwrite_existing);
        auto f=open(wal,L"r+b");
        seek(f.get(),offset);
        int c=fgetc(f.get());
        seek(f.get(),offset);
        fputc(c^1,f.get());
        f.reset();
        must_fail([&]{Engine corrupt(dir);});
    }
    std::cout<<"All engine checks passed\n";
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<"\n"; return 1; }
