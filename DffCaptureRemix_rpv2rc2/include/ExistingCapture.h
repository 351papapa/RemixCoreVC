#pragma once
#include <string>
#include <map>
#include <cctype>
// Validate the JSON before allowing an earlier run to suppress capture.
class CaptureJsonCheck {
  const std::string& text;
  size_t pos=0;
  bool completeChildren=true;
  std::map<std::string,std::string> root;
  void spaces(){while(pos<text.size() && isspace((unsigned char)text[pos]))++pos;}
  bool string() {
    if(pos>=text.size() || text[pos++]!='"')return false;
    while(pos<text.size()) {
      unsigned char c=text[pos++]; if(c=='"')return true;
      if(c<32)return false;
      if(c=='\\') {
        if(pos==text.size())return false; char e=text[pos++];
        if(e=='u') {for(int i=0;i<4;++i)if(pos==text.size() || !isxdigit((unsigned char)text[pos++]))return false;}
        else if(std::string("\"\\/bfnrt").find(e)==std::string::npos)return false;
      }
    }
    return false;
  }
  bool value(int depth) {
    spaces();if(depth>64 || pos==text.size())return false;
    char c=text[pos];
    if(c=='"')return string();
    if(c=='{' || c=='[') {
      bool object=c=='{'; char close=object?'}':']'; ++pos;spaces();
      if(pos<text.size() && text[pos]==close){++pos;return true;}
      while(pos<text.size()) {
        std::string key;
        if(object) {spaces();size_t b=pos;if(!string())return false;key=text.substr(b,pos-b);spaces();if(pos==text.size()||text[pos++]!=':')return false;}
        spaces();size_t b=pos;if(!value(depth+1))return false;
        auto raw=text.substr(b,pos-b);
        if(object && depth==0)root[key]=raw;
        if(object && depth>0 && key=="\"status\"" && raw!="\"render_called\"")completeChildren=false;
        if(object && key=="\"hash_status\"" && raw!="\"observed\"")completeChildren=false;
        if(object && key=="\"draw_calls\"" && raw=="[]"){} // unused material is permitted
        spaces();if(pos==text.size())return false;
        char next=text[pos++];if(next==close)return true;if(next!=',')return false;
      }
      return false;
    }
    for(auto literal:{"true","false","null"}) {size_t n=std::char_traits<char>::length(literal);if(text.compare(pos,n,literal)==0){pos+=n;return true;}}
    if(c=='-')++pos;
    if(pos==text.size() || !isdigit((unsigned char)text[pos]))return false;
    if(text[pos]=='0')++pos;else while(pos<text.size()&&isdigit((unsigned char)text[pos]))++pos;
    if(pos<text.size()&&text[pos]=='.'){++pos;size_t b=pos;while(pos<text.size()&&isdigit((unsigned char)text[pos]))++pos;if(pos==b)return false;}
    if(pos<text.size()&&(text[pos]=='e'||text[pos]=='E')){++pos;if(pos<text.size()&&(text[pos]=='+'||text[pos]=='-'))++pos;size_t b=pos;while(pos<text.size()&&isdigit((unsigned char)text[pos]))++pos;if(pos==b)return false;}
    return true;
  }
public:
  explicit CaptureJsonCheck(const std::string& input):text(input){}
  bool completed(int id,const std::string& quotedDff) {
    if(!value(0))return false;spaces();
    if(pos!=text.size() || root["\"schema\""]!="1" || root["\"model_id\""]!=std::to_string(id) || root["\"dff\""]!=quotedDff)return false;
    auto status=root["\"status\""];
    if(status=="\"no_vertex_meshes\"")return true;
    return status=="\"completed\"" && completeChildren && text.find("\"remix_mesh_hash\"")!=std::string::npos
      && text.find("\"name_source\"")!=std::string::npos;
  }
};
