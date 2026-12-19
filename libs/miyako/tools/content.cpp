import std;
import miyako;
using namespace miyako::content;
using file=std::unique_ptr<std::FILE,decltype(&std::fclose)>;
int main(int argc,char** argv) {
    if(argc!=3) {std::println("miyako_content input.txt output.bin");return 2;}
    file input(std::fopen(argv[1],"rb"),std::fclose);
    if(!input) return 1;
    std::array<node,1024> nodes{};
    struct binding {kind op;std::string name;unsigned index;};
    std::vector<binding> bindings;
    std::array<unsigned,1024> lines{};
    unsigned count{},line{},id{},rev{},conditions{},actions{};
    char text[512]{};
    auto bad=[&]{std::println("{}({}) invalid behavior definition",argv[1],line);return 1;};
    while(std::fgets(text,sizeof(text),input.get())) {
        ++line;
        std::string_view row(text);
        if(row.size()==sizeof(text)-1) return bad();
        auto word=[&]() {
            auto start=row.find_first_not_of(" \r\t\n");
            if(start==row.npos || row[start]=='#') return std::string_view{};
            row.remove_prefix(start);
            auto part=row.substr(0,row.find_first_of(" \r\t\n"));
            row.remove_prefix(part.size());
            return part;
        };
        auto read=[](std::string_view part,unsigned& value) {
            if(part.empty()) return false;
            auto end=part.data()+part.size();
            auto parsed=std::from_chars(part.data(),end,value);
            return parsed.ec==std::errc{} && parsed.ptr==end;
        };
        auto first=word();
        if(first.empty()) continue;
        if(!id) {
            if(first!="tree" || !read(word(),id) || !id || !read(word(),rev) || !rev ||
               !read(word(),conditions) || !read(word(),actions) || !word().empty()) return bad();
            continue;
        }
        if(first=="condition" || first=="action") {
            auto op=first=="condition"?kind::condition:kind::action;
            auto name=word();
            unsigned index{};
            if(count || bindings.size()==nodes.size() || name.empty() ||
               (name.front()>='0' && name.front()<='9') || !read(word(),index) ||
               index>=(op==kind::condition?conditions:actions) || !word().empty()) return bad();
            for(auto& b:bindings) if(b.op==op && (b.name==name || b.index==index)) return bad();
            bindings.push_back({op,std::string(name),index});
            continue;
        }
        if(count==nodes.size()) return bad();
        lines[count]=line;
        auto& n=nodes[count++];
        if(!read(first,n.id)) return bad();
        auto op=symbol<kind>(word());
        if(!op || *op>=unsigned(kind::parallel) || !read(word(),n.first) || !read(word(),n.count)) return bad();
        n.op=kind(*op);
        auto arg=word();
        if(!word().empty()) return bad();
        if(!read(arg,n.arg)) {
            auto it=std::find_if(bindings.begin(),bindings.end(),[&](const binding& b){
                return b.op==n.op && b.name==arg;
            });
            if(it==bindings.end()) return bad();
            n.arg=it->index;
        }
    }
    if(std::ferror(input.get())) return 1;
    std::array<std::byte,asset::bytes(1024)> bytes{};
    unsigned diagnostic{};
    if(!tree<1024>::compile(std::span(nodes).first(count),rev,conditions,actions,&diagnostic)) {
        if(count) line=lines[diagnostic];
        return bad();
    }
    auto n=asset::encode<1024>(id,rev,conditions,actions,std::span(nodes).first(count),bytes);
    if(!n || !asset::decode<1024>(id,std::span(bytes).first(*n))) return bad();
    file output(std::fopen(argv[2],"wb"),std::fclose);
    if(!output || std::fwrite(bytes.data(),1,*n,output.get())!=*n || std::fclose(output.release())) return 1;
    std::println("{} nodes and {} bytes",count,*n);
    return 0;
}
