// Portable policy-test shim only. The native target uses actual UE types.
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
using int32 = int32_t;
using uint64 = uint64_t;
using TCHAR = char;
#define TEXT(X) X
#define INDEX_NONE (-1)
#define UE_ARRAY_COUNT(X) (sizeof(X)/sizeof((X)[0]))
namespace ESearchCase { enum Type { CaseSensitive, IgnoreCase }; }
class FString {
    std::string Value;
public:
    FString(const char* x) : Value(x) {}
    FString(std::string x) : Value(std::move(x)) {}
    FString TrimStartAndEnd() const {
        size_t begin=0,end=Value.size();
        while(begin<end && std::isspace(static_cast<unsigned char>(Value[begin]))) ++begin;
        while(end>begin && std::isspace(static_cast<unsigned char>(Value[end-1]))) --end;
        return Value.substr(begin,end-begin);
    }
    bool Equals(const char* text, ESearchCase::Type mode) const {
        if(mode==ESearchCase::CaseSensitive) return Value==text;
        std::string v=Value,b=text;
        auto lower=[](unsigned char c){return static_cast<char>(std::tolower(c));};
        std::transform(v.begin(),v.end(),v.begin(),lower);
        std::transform(b.begin(),b.end(),b.begin(),lower);
        return v==b;
    }
    bool operator==(const FString& b) const { return Value==b.Value; }
    static FString FromInt(int32 n) { return std::to_string(n); }
};
struct FMath {
    static uint64 Max(uint64 a,uint64 b) { return a>b?a:b; }
};
