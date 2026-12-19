#pragma once
#include <string>
#include <algorithm>
#include <cctype>
#include <cstdint>
class String : public std::string {
public:
    String() : std::string() {}
    String(const char* s) : std::string(s?s:"") {}
    String(const std::string& s) : std::string(s) {}
    String& operator=(const char* s) { std::string::operator=(s?s:""); return *this; }
    String& operator=(const std::string& s) { std::string::operator=(s); return *this; }
    unsigned length() const { return size(); }
    bool concat(const char* s) { append(s); return true; }
    bool concat(const char* s, unsigned n) { append(s,n); return true; }
    String substring(unsigned start, unsigned end) const { return substr(start,end-start); }
    String substring(unsigned start) const { return substr(start); }
    int indexOf(char c, unsigned start=0) const { auto p=find(c,start); return p==npos?-1:int(p); }
    int indexOf(const char* c, unsigned start=0) const { auto p=find(c,start); return p==npos?-1:int(p); }
    bool startsWith(const char* s) const { return find(s)==0; }
    bool endsWith(const char* s) const { std::string t(s); return size()>=t.size()&&compare(size()-t.size(),t.size(),t)==0; }
    void trim() { auto a=find_first_not_of(" \t\r\n"),b=find_last_not_of(" \t\r\n"); *this=a==npos?"":substr(a,b-a+1); }
    void toLowerCase() { std::transform(begin(),end(),begin(),[](unsigned char c){return std::tolower(c);}); }
};
