#include "krypton.hpp"
#include <chrono>
#include <iostream>

using namespace krypton;
using Clock = std::chrono::steady_clock;
static double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now()-start).count();
}
static Row sample(size_t i) {
    auto digits=std::to_string(i);
    return {"txn-"+std::string(12-digits.size(),'0')+digits,
            std::string(64-digits.size(),'x')+digits};
}
static size_t positive(const char* arg) {
    std::string s=arg;
    require(!s.empty() && s.find_first_not_of("0123456789")==std::string::npos,"expected positive integer");
    auto n=std::stoull(s);
    require(n>0 && n<=1000000000,"integer outside supported range");
    return n;
}
// Native bytes on stdin avoid the Windows argv code page and preserve embedded newlines.
static std::string read_field(size_t limit) {
    u32 length=0;
    require(bool(std::cin.read(reinterpret_cast<char*>(&length),sizeof(length))),"missing field length");
    require(length<=limit,"field too long");
    std::string bytes(length,'\0');
    require(bool(std::cin.read(bytes.data(),length)),"incomplete field");
    return bytes;
}
int main(int argc,char** argv) try {
    require(argc>=3,"usage: krypton put DIR KEY VALUE | get DIR KEY | bench-write DIR ROWS BATCH | bench-open DIR ROWS");
    std::string cmd=argv[1];
    if (cmd=="bench-write" && argc==5) {
        auto count=positive(argv[3]), width=positive(argv[4]);
        require(!fs::exists(argv[2]) || fs::is_empty(argv[2]),"benchmark needs an empty directory");
        Engine db(argv[2]);
        auto start=Clock::now();
        for (size_t i=0;i<count;) {
            Batch rows;
            while (i<count && rows.size()<width) rows.push_back(sample(i++));
            db.put_batch(rows);
        }
        std::cout<<seconds(start)<<std::endl;
        // Parent kills us while handles and the recovered memtable are still live.
#ifdef _WIN32
        Sleep(INFINITE);
#else
        pause();
#endif
    } else if (cmd=="bench-open" && argc==4) {
        auto count=positive(argv[3]);
        auto start=Clock::now();
        Engine db(argv[2]);
        auto elapsed=seconds(start);
        for (size_t i=0;i<count;++i) {
            auto [k,v]=sample(i);
            require(db.get(k)==v,"recovered value mismatch");
        }
        std::cout<<elapsed<<" "<<db.replayed()<<"\n";
    } else if (argc==3 && (cmd=="put-stdio" || cmd=="get-stdio")) {
#ifdef _WIN32
        require(_setmode(_fileno(stdin),_O_BINARY)!=-1,"cannot open binary stdin");
#endif
        auto key=read_field(1024);
        if (cmd=="put-stdio") {
            auto value=read_field(65536);
            Engine(argv[2]).put(std::move(key),std::move(value));
        } else {
            auto value=Engine(argv[2]).get(key);
            if (!value) return 2;
#ifdef _WIN32
            require(_setmode(_fileno(stdout),_O_BINARY)!=-1,"cannot open binary stdout");
#endif
            std::cout.write(value->data(),static_cast<std::streamsize>(value->size()));
            require(bool(std::cout.flush()),"cannot write record");
        }
    } else if (cmd=="put" && argc==5) {
        Engine(argv[2]).put(argv[3],argv[4]);
    } else if (cmd=="get" && argc==4) {
        auto value=Engine(argv[2]).get(argv[3]);
        if (!value) return 2;
        std::cout<<*value<<"\n";
    } else throw std::runtime_error("invalid command or arguments");
    return 0;
} catch (const std::exception& e) { std::cerr<<e.what()<<"\n"; return 1; }
