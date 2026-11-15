#include "HostIni.h"
#include "CoreIni.h"
#include <windows.h>
#include <algorithm>
#include <mutex>

namespace host_ini {
namespace {
using std::string;
using std::string_view;
using std::filesystem::path;
std::mutex writeMutex;

bool ascii(string_view s) {
    return std::all_of(s.begin(), s.end(), [](unsigned char c){ return c >= 32 && c < 127; });
}
bool validName(string_view s) {
    return !s.empty() && ascii(s) && s.find_first_of("=[];#") == s.npos;
}
char fold(char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; }
bool same(string_view a, string_view b) {
    return a.size() == b.size() && std::equal(a.begin(),a.end(),b.begin(),[](char x,char y){return fold(x)==fold(y);});
}
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
bool loadBytes(const path& file, string& dest) {
    Handle h{ CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr) };
    LARGE_INTEGER size{};
    if (h.value == INVALID_HANDLE_VALUE || !GetFileSizeEx(h.value,&size) || size.QuadPart > 16*1024*1024) return false;
    dest.resize(static_cast<size_t>(size.QuadPart));
    DWORD n = 0;
    return ReadFile(h.value,dest.data(),static_cast<DWORD>(dest.size()),&n,nullptr) && n == dest.size();
}
struct Match {
    Value value;
    size_t start=0, end=0, line=0, next=0;
    bool sectionFound=false;
};
struct Document {
    string raw, chars;
    size_t bom=0, step=1;
    bool bigEndian=false;
    bool missing=false;
    bool load(const path& file) {
        missing=false;
        if (loadBytes(file,raw)) return parse();
        // A fresh installation creates the unified file only when Save commits.
        if (_wcsicmp(file.filename().c_str(),L"RemixCore.ini")!=0 ||
            _wcsicmp(file.parent_path().filename().c_str(),L"VCRTXRemix")!=0 ||
            GetFileAttributesW(file.c_str())!=INVALID_FILE_ATTRIBUTES) return false;
        const auto error=GetLastError();
        if (error!=ERROR_FILE_NOT_FOUND && error!=ERROR_PATH_NOT_FOUND) return false;
        missing=true;
        raw="\xff\xfe";
        return parse();
    }
    bool parse() {
        chars.clear(); step=1; bom=0; bigEndian=false;
        if (raw.compare(0,2,"\xff\xfe")==0 || raw.compare(0,2,"\xfe\xff")==0) {
            step=2; bom=2; bigEndian=raw[0]=='\xfe';
        } else if (raw.compare(0,3,"\xef\xbb\xbf")==0) bom=3;
        if ((raw.size()-bom)%step != 0) return false;
        chars.reserve((raw.size()-bom)/step);
        for (size_t p=bom;p<raw.size();p+=step) {
            unsigned c=static_cast<unsigned char>(raw[p]);
            if (step==2) {
                unsigned d=static_cast<unsigned char>(raw[p+1]);
                c=bigEndian ? c*256+d : c+d*256;
            }
            if (!c) return false;
            chars.push_back(c<128 ? static_cast<char>(c) : '\x7f');
        }
        return true;
    }
    string encode(string_view s) const {
        string bytes;
        for (char c:s) {
            if (step==2 && bigEndian) bytes.push_back(0);
            bytes.push_back(c);
            if (step==2 && !bigEndian) bytes.push_back(0);
        }
        return bytes;
    }
    string newline() const {
        size_t i=chars.find_first_of("\r\n");
        if (i==chars.npos || chars.compare(i,2,"\r\n")==0) return "\r\n";
        return chars.substr(i,1);
    }
    Match find(string_view section,string_view key) const {
        Match m;
        for (size_t line=0;line<chars.size();) {
            size_t e=chars.find_first_of("\r\n",line);
            if (e==chars.npos) e=chars.size();
            size_t next=e;
            if (next<chars.size() && chars[next]=='\r') ++next;
            if (next<chars.size() && chars[next]=='\n') ++next;
            string_view v(chars.data()+line,e-line);
            size_t a=v.find_first_not_of(" \t");
            if (a!=v.npos && v[a]=='[') {
                size_t z=v.find(']',a+1);
                if (z!=v.npos) {
                    if (m.sectionFound) { m.start=m.end=line; return m; }
                    m.sectionFound=same(v.substr(a+1,z-a-1),section);
                }
            } else if (m.sectionFound && a!=v.npos && v[a]!=';' && v[a]!='#') {
                size_t eq=v.find('=',a);
                if (eq!=v.npos && eq>a) {
                    size_t k=v.find_last_not_of(" \t",eq-1);
                    if (same(v.substr(a,k-a+1),key)) {
                        size_t b=eq+1;
                        while (b<v.size() && (v[b]==' ' || v[b]=='\t')) ++b;
                        size_t z=v.find_first_of(";#",b);
                        if (z==v.npos) z=v.size();
                        while (z>b && (v[z-1]==' ' || v[z-1]=='\t')) --z;
                        if (z-b>=2 && (v[b]=='"' || v[b]=='\'') && v[b]==v[z-1]) { ++b; --z; }
                        m.line=line; m.next=next;
                        m.start=line+b; m.end=line+z; m.value={true,string(v.substr(b,z-b))};
                        return m;
                    }
                }
            }
            line=next;
        }
        m.start=m.end=chars.size();
        return m;
    }
    string edit(const Match& m,string_view section,string_view key,string_view value) {
        string replacement;
        if (m.value.present) replacement=value;
        else {
            string nl=newline();
            bool terminated = m.start && (chars[m.start-1]=='\n' || chars[m.start-1]=='\r');
            if (m.start && !terminated) replacement+=nl;
            if (!m.sectionFound) replacement+="["+string(section)+"]"+nl;
            replacement+=string(key)+"="+string(value);
            if (terminated || m.start!=chars.size() || chars.empty()) replacement+=nl;
        }
        raw.replace(bom+m.start*step,(m.end-m.start)*step,encode(replacement));
        return replacement;
    }
};
bool resolve(const path& file,string_view section,string_view key,path& target,string& physicalSection) {
    if (!validName(section) || !validName(key)) return false;
    const auto location=coreini::resolve(file,std::wstring(section.begin(),section.end()));
    if (location.path.empty() || !std::all_of(location.section.begin(),location.section.end(),[](wchar_t c){return c>=32 && c<127;})) return false;
    std::error_code error;
    target=std::filesystem::absolute(location.path,error).lexically_normal();
    if (error) return false;
    for (wchar_t c:location.section) physicalSection.push_back(static_cast<char>(c));
    return validName(physicalSection);
}
bool save(const path& target,const string& expected,const string& contents,bool create=false) {
    if (create) {
        std::error_code error;
        std::filesystem::create_directory(target.parent_path(),error);
        if (error) return false;
    }
    static unsigned seq=0; // protected by writeMutex
    path tmp=target;
    tmp+=L".panel-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(++seq)+L".tmp";
    bool ready=false;
    {
        Handle h{CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr)};
        if (h.value==INVALID_HANDLE_VALUE) return false;
        DWORD n=0;
        ready=WriteFile(h.value,contents.data(),static_cast<DWORD>(contents.size()),&n,nullptr)
           && n==contents.size() && FlushFileBuffers(h.value);
    }
    if (create) {
        // Publish all bytes at once. MoveFileEx without REPLACE_EXISTING
        // cannot clobber an editor that created a file since the preflight.
        if (ready && MoveFileExW(tmp.c_str(),target.c_str(),MOVEFILE_WRITE_THROUGH)) return true;
        DeleteFileW(tmp.c_str());
        return false;
    }
    // Deny in-place writers while replacing. An independent atomic rename can
    // still win between a path check and ReplaceFileW. Ask Windows to retain
    // the actual displaced file, then validate it before finalizing the save.
    Handle guard{CreateFileW(target.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,
                            nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
    string current;
    path previous=tmp; previous+=L".previous";
    if (!ready || guard.value==INVALID_HANDLE_VALUE || !loadBytes(target,current) || current!=expected ||
        !ReplaceFileW(target.c_str(),tmp.c_str(),previous.c_str(),0,nullptr,nullptr)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (loadBytes(previous,current) && current==expected) {
        DeleteFileW(previous.c_str());
        return true;
    }
    // A foreign version was displaced. Keep any subsequent editor's file and
    // the displaced copy. Otherwise put the displaced version back in place.
    if (loadBytes(target,current) && current==contents) {
        path raced=tmp; raced+=L".competing";
        if (ReplaceFileW(target.c_str(),previous.c_str(),raced.c_str(),0,nullptr,nullptr) &&
            loadBytes(raced,current) && current==contents) DeleteFileW(raced.c_str());
    }
    return false;
}
void undoNewFile(const path& target,const string& contents) {
    Handle guard{CreateFileW(target.c_str(),GENERIC_READ|DELETE,FILE_SHARE_READ,
                             nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
    string current;
    if (guard.value!=INVALID_HANDLE_VALUE && loadBytes(target,current) && current==contents) {
        FILE_DISPOSITION_INFO disposition{TRUE};
        SetFileInformationByHandle(guard.value,FileDispositionInfo,&disposition,sizeof(disposition));
    }
}
struct Edit {
    Key logical;
    path target;
    string section;
    Value baseline;
    string desired;
    bool live = false;
};
bool active=false;
std::vector<Edit> edits;

bool equalValue(const Value& a,const Value& b) { return a.present==b.present && a.text==b.text; }
auto findEdit(const path& target,string_view section,string_view key) {
    return std::find_if(edits.begin(),edits.end(),[&](const Edit& e){
        return _wcsicmp(e.target.c_str(),target.c_str())==0 &&
               same(e.section,section) && same(e.logical.key,key);
    });
}

bool readPreview(const coreini::Location& location,const char* key,string& value) {
    std::lock_guard<std::mutex> lock(writeMutex);
    const auto section=coreini::asciiSection(location.section);
    // Most polling reads do not address a draft. Resolve a path only after a
    // section/key match, without reading or copying the configuration file.
    for (const auto& e:edits) {
        if (!e.live || !same(e.logical.key,key) || !same(e.section,section)) continue;
        std::error_code error;
        const auto target=std::filesystem::absolute(location.path,error).lexically_normal();
        if (!error && _wcsicmp(e.target.c_str(),target.c_str())==0) {
            value=e.desired;
            return true;
        }
    }
    return false;
}

void updateReader() {
    const bool live=std::any_of(edits.begin(),edits.end(),[](const Edit& edit){return edit.live;});
    coreini::previewReader.store(live ? readPreview : nullptr);
}

}
bool read(const path& file,string_view section,string_view key,Value& out) {
    Request request{section,key,{}};
    readMany(file,&request,1);
    out=std::move(request.value);
    return request.readable;
}
void readMany(const path& file,Request* requests,size_t count) {
    std::lock_guard<std::mutex> lock(writeMutex);
    Document doc;
    path lastFile;
    bool loaded=false;
    for (size_t i=0;i<count;++i) {
        auto& request=requests[i];
        path target; string name;
        request.readable=false;
        request.value={};
        if (!resolve(file,request.section,request.key,target,name)) continue;
        if (target!=lastFile) {
            doc={};
            loaded=doc.load(target);
            lastFile=target;
        }
        if (!loaded) continue;
        request.value=doc.find(name,request.key).value;
        const auto edit=findEdit(target,name,request.key);
        if (edit!=edits.end())
            request.value={true,edit->desired};
        request.readable=!request.value.present || ascii(request.value.text);
    }
}
bool write(const path& file,string_view section,string_view key,const Value& expected,
           string_view newValue,bool livePreview) {
    if (!ascii(newValue) || newValue.find_first_of(";#\"'")!=newValue.npos) return false;
    std::lock_guard<std::mutex> lock(writeMutex);
    path target; string name; Document doc;
    if (!resolve(file,section,key,target,name) || !doc.load(target)) return false;
    auto match=doc.find(name,key);
    auto existing=findEdit(target,name,key);
    const bool known=existing!=edits.end();
    if (known && existing->live!=livePreview) return false;
    const Value& disk=known ? existing->baseline : expected;
    if (!equalValue(match.value,disk) || (known && !equalValue(expected,{true,existing->desired}))) return false;
    if (expected.present && expected.text==newValue) return true;
    Edit next=known ? *existing : Edit{};
    if (!known) {
        next.logical={file,string(section),string(key)};
        next.target=target; next.section=name; next.baseline=match.value;
    }
    if (!active) {
        if (doc.missing) return false;
        string original=doc.raw;
        doc.edit(match,name,key,newValue);
        if (!save(target,original,doc.raw)) return false;
    }
    else {
        next.desired=string(newValue);
        next.live=livePreview;
        if (equalValue(next.baseline,{true,next.desired})) {
            if (known) edits.erase(existing);
        } else if (known) *existing=std::move(next);
        else edits.push_back(std::move(next));
        updateReader();
    }
    return true;
}
void beginSession() {
    std::lock_guard<std::mutex> lock(writeMutex);
    active=true;
}
bool stageBatch(const path& file, const std::vector<StagedWrite>& writes) {
    std::lock_guard<std::mutex> lock(writeMutex);
    if (!active) return false;
    auto proposed = edits;
    Document doc;
    path loadedFile;
    for (const auto& w : writes) {
        if (!ascii(w.value) || w.value.find_first_of(";#\"'") != w.value.npos) return false;
        path target; string section;
        if (!resolve(file, w.section, w.key, target, section)) return false;
        if (loadedFile != target) {
            if (!doc.load(target)) return false;
            loadedFile = target;
        }
        const auto disk = doc.find(section, w.key).value;
        auto existing = std::find_if(proposed.begin(), proposed.end(), [&](const Edit& e) {
            return _wcsicmp(e.target.c_str(), target.c_str()) == 0 && same(e.section, section) && same(e.logical.key, w.key);
        });
        const bool known = existing != proposed.end();
        if (known && (existing->live || !equalValue(w.expected, {true, existing->desired}))) return false;
        if (!equalValue(disk, known ? existing->baseline : w.expected)) return false;
        if (equalValue(disk, {true, w.value})) { if (known) proposed.erase(existing); continue; }
        Edit next;
        next.logical = {file, w.section, w.key}; next.target = target; next.section = section;
        next.baseline = disk; next.desired = w.value; next.live = false;
        if (known) *existing = std::move(next); else proposed.push_back(std::move(next));
    }
    edits.swap(proposed);
    updateReader();
    return true;
}
size_t pendingCount() {
    std::lock_guard<std::mutex> lock(writeMutex);
    return edits.size();
}
Result saveSession() {
    std::lock_guard<std::mutex> lock(writeMutex);
    Result r;
    struct Change { path target; Document doc; string original; };
    std::vector<Change> files;
    for (size_t i=0;i<edits.size();++i) {
        Edit& e=edits[i];
        auto it=std::find_if(files.begin(),files.end(),[&](const Change& f){return f.target==e.target;});
        if (it==files.end()) {
            files.push_back({e.target,{},{}});
            it=std::prev(files.end());
            if (!it->doc.load(e.target)) {r.ok=false;break;}
            it->original=it->doc.raw;
        }
        auto m=it->doc.find(e.section,e.logical.key);
        if (equalValue(m.value,{true,e.desired})) continue;
        if (!equalValue(m.value,e.baseline)) {r.conflicts.push_back(e.logical);r.ok=false;continue;}
        it->doc.edit(m,e.section,e.logical.key,e.desired);
        it->doc.parse();
    }
    size_t passed=0;
    if (r.ok) {
        for (const Change& f:files) {
            string current;
            if (f.doc.raw==f.original ? !loadBytes(f.target,current) || current!=f.original :
                !save(f.target,f.original,f.doc.raw,f.doc.missing)) { r.ok=false; break; }
            ++passed;
        }
    }
    if (r.ok) {
        for (const auto& e:edits) r.changed.push_back(e.logical);
        edits.clear();
    } else {
        // Undo only the exact version we wrote. If an outside edit wins this
        // race, retry accepts an already-applied value or reports a conflict.
        while (passed) {
            const Change& f=files[--passed];
            if (f.doc.missing) undoNewFile(f.target,f.doc.raw);
            else if (f.doc.raw!=f.original) save(f.target,f.doc.raw,f.original);
        }
    }
    updateReader();
    r.pending=edits.size();
    return r;
}
Result revertSession(bool closing) {
    std::lock_guard<std::mutex> lock(writeMutex);
    Result r;
    for (const auto& e:edits) {
        r.changed.push_back(e.logical);
    }
    edits.clear();
    updateReader();
    if (closing) active=false;
    return r;
}

// Resolve logical module keys consistently for the optional WorldMesh preview bridge.
extern "C" __declspec(dllexport) int __cdecl RemixCoreVC_GetWorldMeshModePreview(const wchar_t* iniPath) {
    if (!iniPath || !*iniPath) return -1;
    auto read=coreini::previewReader.load();
    string value;
    if (!read || !read(coreini::resolve(iniPath,L"WorldMesh"),"Mode",value)) return -1;
    return value.size()==1 && value[0]>='0' && value[0]<='3' ? value[0]-'0' : -1;
}
}
