# # Cách 1, đây là cách chạng Makefile đơn giản, chạy được.

# CUR_DIR := .
# SRC_DIR := ${CUR_DIR}/src
# OBJ_DIR := ${CUR_DIR}/obj
# INC_DIR := ${CUR_DIR}/include
# LIB_DIR := ${CUR_DIR}/lib
# NAME_STATIC_LIB := calc
# NAME_SHARED_LIB := logger

# FLAGS := -I$(INC_DIR) # Tìm thư viện

# static:
# 	gcc -c $(SRC_DIR)/calc.c -o $(OBJ_DIR)/calc.o $(FLAGS) && ar rcs $(LIB_DIR)/lib$(NAME_STATIC_LIB).a $(OBJ_DIR)/calc.o 

# shared:
# 	gcc -fPIC -c $(SRC_DIR)/logger.c -o $(OBJ_DIR)/logger.o $(FLAGS) && gcc -shared -o $(LIB_DIR)/lib$(NAME_SHARED_LIB).so $(OBJ_DIR)/logger.o


# compile_main: static shared
# 	gcc $(SRC_DIR)/main.c -I$(INC_DIR) -L$(LIB_DIR) -l$(NAME_STATIC_LIB) -l$(NAME_SHARED_LIB) -o $(CUR_DIR)/main

# run:
# 	LD_LIBRARY_PATH=$(LIB_DIR) $(CUR_DIR)/main

# clean:
# 	rm -f $(OBJ_DIR)/*.o
# 	rm -f $(LIB_DIR)/lib$(NAME_STATIC_LIB).a
# 	rm -f $(LIB_DIR)/lib$(NAME_SHARED_LIB).so
# 	rm -f $(CUR_DIR)/main

# rebuild: clean compile_main

#--------------------------------------------------------------------------------------------------------------------

# Cách 2: đây là cách dùng biến SRC_FILES và OBJ_FILES để tự động tìm kiếm các file .c và tạo ra các file .o tương ứng. Cách này giúp Makefile trở nên linh hoạt hơn, dễ dàng mở rộng khi thêm nhiều file nguồn mới.
# Cách làm này không có gì phức tạp, nó giống như makefile cơ bản, chú ý kỹ là có thể giải thích được luôn.


# Đường dẫn
CUR_DIR := .
SRC_DIR := ${CUR_DIR}/src
OBJ_DIR := ${CUR_DIR}/obj
INC_DIR := ${CUR_DIR}/include
LIB_DIR := ${CUR_DIR}/lib
BIN_DIR := $(CUR_DIR)/bin
LOG_FILE := $(CUR_DIR)/app.log

# Khai báo biến
NAME_STATIC_LIB := calc
NAME_SHARED_LIB := logger

STATIC_LIB := $(LIB_DIR)/lib$(NAME_STATIC_LIB).a
SHARED_LIB := $(LIB_DIR)/lib$(NAME_SHARED_LIB).so
TARGET := $(BIN_DIR)/main

FLAGS := -I$(INC_DIR) 

# Tìm kiếm file
SRC_FILES := $(wildcard $(SRC_DIR)/*.c) # wildcard là hàm tìm kiếm các file theo mẫu
# Đây là một hàm tìm kiếm các file có phần mở rộng là .c trong thư mục src. Nó sẽ trả về danh sách các file .c tìm được, ví dụ: src/calc.c src/logger.c
OBJ_FILES := $(patsubst $(SRC_DIR)/%.c, $(OBJ_DIR)/%.o, $(SRC_FILES)) 
# patsubst là hàm thay thế mẫu. Cú pháp của patsubst: $(patsubst mẫu_cũ,mẫu_mới,danh_sách)
# Trong trường hợp này, nó sẽ thay thế phần mở rộng .c của các file trong danh sách SRC_FILES bằng phần mở rộng .o và đặt chúng vào thư mục obj. Ví dụ: src/calc.c sẽ trở thành obj/calc.o, src/logger.c sẽ trở thành obj/logger.o

HEADER_FILES := $(wildcard $(INC_DIR)/*.h) # Tìm kiếm các file header .h trong thư mục include

# Lấy object của chương trình chính
STATIC_OBJ := $(OBJ_DIR)/calc.o
SHARED_OBJ := $(OBJ_DIR)/logger.o

MAIN_OBJS := $(filter-out $(STATIC_OBJ) $(SHARED_OBJ), $(OBJ_FILES))
# Hàm filter-out sẽ loại bỏ các phần tử trong danh sách, nó loại bỏ calc.o và logger.o.
# Cú pháp là: $(filter-out phần_tử_cần_loại_bỏ, danh_sách)

# Target chính
all: compile_main
libs: static shared

# PATTERN RULES

$(SHARED_OBJ): FLAGS += -fPIC
$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c # % là ký tự đại diện, nó sẽ khớp với bất kỳ tên file nào. Ví dụ: nếu có file src/calc.c, thì % sẽ khớp với calc, và target sẽ là obj/calc.o
	mkdir -p $(OBJ_DIR) 
# Tạo thư mục obj nếu chưa tồn tại
	gcc -c $< -o $@ $(FLAGS) 
# $< là file nguồn, $@ là file đích. Ví dụ: nếu target là obj/calc.o, thì $< sẽ là src/calc.c, và $@ sẽ là obj/calc.o, FLAGS sẽ có thêm -fPIC nếu là logger.o, nó lấy được tên file là nhờ %

# STATIC LIBRARY
static: $(STATIC_LIB)

$(STATIC_LIB): $(STATIC_OBJ)
	mkdir -p $(LIB_DIR) 
	ar rcs $@ $^
# $@ là target, $^ là tất cả các prerequisites. Ví dụ: nếu target là libcalc.a, thì $@ sẽ là libcalc.a, và $^ sẽ là obj

# SHARED LIBRARY
shared: $(SHARED_LIB)

$(SHARED_LIB): $(SHARED_OBJ)
	mkdir -p $(LIB_DIR) 
	gcc -shared -o $@ $^

# COMPILE MAIN PROGRAM
compile_main: $(TARGET)

$(TARGET): $(MAIN_OBJS) $(STATIC_LIB) $(SHARED_LIB)
	mkdir -p $(BIN_DIR)
	gcc $(MAIN_OBJS) -L$(LIB_DIR) \
		-l$(NAME_STATIC_LIB) \
		-l$(NAME_SHARED_LIB) \
		-Wl,-rpath,'$$ORIGIN/../lib' \
		-o $@
# nhờ -Wl,-rpath,'$$ORIGIN/../lib'  mà không cần dùng LD_LIBRARY_PATH

# run
run: all
	$(TARGET)

# clean
clean:
	rm -rf $(OBJ_DIR) $(LIB_DIR) $(BIN_DIR) $(LOG_FILE)

rebuild: clean all

verify: run
	ldd $(SHARED_LIB)
	ldd $(TARGET)
	nm $(STATIC_LIB)
	cat $(LOG_FILE)