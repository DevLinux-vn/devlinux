CUR_DIR := .
APP_DIR := ${CUR_DIR}/app
SRC_DIR := ${CUR_DIR}/src
OBJ_DIR := ${CUR_DIR}/obj
INC_DIR := ${CUR_DIR}/include
LIB_DIR := ${CUR_DIR}/lib
NAME_LIB := mathutils

FLAGS := -I$(INC_DIR) # Tìm thư viện

all: compile_main

create_obj_staticlib:
	mkdir -p $(OBJ_DIR)
	gcc -c $(SRC_DIR)/mathutils.c -o $(OBJ_DIR)/mathutils.o $(FLAGS)

create_staticlib: create_obj_staticlib
	mkdir -p $(LIB_DIR)
	ar rcs $(LIB_DIR)/lib$(NAME_LIB).a $(OBJ_DIR)/mathutils.o 

compile_main: create_staticlib
# Nếu prerequisite là một target có rule, Make có thể tự động thực hiện rule đó, chứ không chỉ kiểm tra sự tồn tại của nó.
	gcc $(APP_DIR)/main.c -I$(INC_DIR) -L$(LIB_DIR) -l$(NAME_LIB) -o $(CUR_DIR)/main

# -I (chữ i viết hoa): Chỉ định đường dẫn tìm kiếm header file (.h).
# -L (chữ L viết hoa): Chỉ định đường dẫn tìm kiếm library (.a, .so).
# -l (chữ L viết thường): Chỉ định tên thư viện cần liên kết.

# gcc							Trình biên dịch C
# $(APP_DIR)/main.c			File mã nguồn đầu vào nằm trong thư mục app
# -I$(INC_DIR)				Tìm header file (.h) trong thư mục include
# -L$(LIB_DIR)				Tìm library (.a, .so) trong thư mục lib
# -l$(NAME_LIB)				Liên kết với thư viện lib$(NAME_LIB)
# -o $(CUR_DIR)/main			Tạo file thực thi tên main

run: compile_main
	./main
# Khi chạy chương trình của thư viện static lib, trong quá trình biên dịch, file thực thi sẽ chứa cả mã máy file main và mã máy file thư 
# viện static lib. Khi chạy chương trình, hệ điều hành sẽ tải toàn bộ mã máy vào bộ nhớ và thực thi. Khi đó chỉ cần chạy là được, không cần 
# phải có thư viện static lib nữa. Tức là không cần phải có file staticlib trong quá trình chạy

clean:
	rm -rf $(OBJ_DIR)
	rm -rf $(LIB_DIR)
	rm -rf $(CUR_DIR)/main

rebuild: clean 
	$(MAKE) all
# $(MAKE) all nó tương đương với make all. Bố trí rebuild vậy là tránh trường hợp chạy song song bằng câu lệnh make -j4 rebuild
# nếu dùng rebuild: clean all thì khi chạy song song, nó sẽ thực hiện clean và all cùng 1 lúc, điều đó sẽ xảy ra xung đột
# Dùng $(MAKE) all, khi đó nó sẽ hiện ra thông báo này, nó không phải lỗi, đại loại là (make[1]: Entering directory '/home/hau/devlinux/embedded-linux/K26.2/dinh-van-hau/session-02/Exercise_1')