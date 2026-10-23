#include <iostream>
#include <string>

int main() {
    std::string s(8, '-');
    std::cout << "sizeof(std::string) = " << sizeof(std::string) << "\n";
    std::cout << "capacity() = " << s.capacity() << "\n";
    std::cout << "object addr = " << (void*)&s << "\n";
    std::cout << "data   addr = " << (void*)s.data() << "\n";

    std::string t = s;
    std::cout << "copy data addr = " << (void*)t.data() << "\n";

    std::string u(45, '-');
    std::cout << "u data addr = " << (void*)u.data() << " (heap if outside object)\n";
}
