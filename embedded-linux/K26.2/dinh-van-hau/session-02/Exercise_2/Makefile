CUR_DIR := .
INC_DIR := ${CUR_DIR}/include
SRC_DIR := ${CUR_DIR}/src
BUILD_DIR := ${CUR_DIR}/build
BIN_DIR := ${CUR_DIR}/bin

NAME_LIB := stringutils

FLAGS := -I$(INC_DIR) # Tìm thư viện

all: compile_main

create_obj_sharedlib:
	mkdir -p $(BUILD_DIR)
	gcc -fPIC -c $(SRC_DIR)/stringutils.c -o $(BUILD_DIR)/stringutils.o $(FLAGS)

create_sharedlib: create_obj_sharedlib
	mkdir -p $(BIN_DIR)
	gcc -shared -o $(BIN_DIR)/lib$(NAME_LIB).so $(BUILD_DIR)/stringutils.o 

compile_main: create_sharedlib
# Nếu prerequisite là một target có rule, Make có thể tự động thực hiện rule đó, chứ không chỉ kiểm tra sự tồn tại của nó.
	gcc main.c -I$(INC_DIR) -L$(BIN_DIR) -l$(NAME_LIB) -o $(BIN_DIR)/main

# -I (chữ i viết hoa): Chỉ định đường dẫn tìm kiếm header file (.h).
# -L (chữ L viết hoa): Chỉ định đường dẫn tìm kiếm library (.a, .so).
# -l (chữ L viết thường): Chỉ định tên thư viện cần liên kết.

run: all
	LD_LIBRARY_PATH=$(BIN_DIR) $(BIN_DIR)/main
# Nó được tách thành 2 phần là LD_LIBRARY_PATH=$(BIN_DIR) và $(BIN_DIR)/main được ngăn cách bởi khoảng trắng
# LD_LIBRARY_PATH=$(BIN_DIR) là một biến môi trường, nó chỉ định đường dẫn tìm kiếm thư viện động (.so) trong quá trình 
# chạy chương trình, chỉ khi nó có tên là LD_LIBRARY_PATH thì mới được hệ điều hành nhận diện. $(BIN_DIR)/main là file thực thi, 
# nó sẽ được chạy sau khi biến môi trường LD_LIBRARY_PATH được thiết lập.

# Đối với shared lib, bắt buộc phải chỉ ra thư viện .so trong quá trình thực thi, nó khác với static lib là không cần chỉ ra
verify: all
	LD_LIBRARY_PATH=$(BIN_DIR) ldd $(BIN_DIR)/main
	
clean:
	rm -rf $(BUILD_DIR)
	rm -rf $(BIN_DIR)

rebuild: clean
	$(MAKE) all