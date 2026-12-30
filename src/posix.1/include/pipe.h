
#define PIPE_BUF_SIZE 4096  // или брать из конфига?

typedef struct pipe_buf {
    uint8_t  buf[PIPE_BUF_SIZE];
    uint32_t read_pos;
    uint32_t write_pos;
    uint32_t count;          // байт в буфере сейчас
    int      readers;        // счётчик открытых read-концов
    int      writers;        // счётчик открытых write-концов
    SemaphoreHandle_t mutex;
    TaskHandle_t      reader_task;  // для уведомления при записи
    TaskHandle_t      writer_task;  // для уведомления при чтении
    TaskHandle_t poll_task;  // таск ожидающий в poll()
} pipe_buf_t;


typedef struct FDESC_s {
    FIL* fp;
    unsigned int flags;
    char* path;
    pipe_buf_t*  pipe;   // != NULL => это pipe-дескриптор
    int          pipe_end; // 0 = read, 1 = write
} FDESC;

#define FD_NO_FILE ((FIL*)-1) // fp of a closed descriptor (0 is stdin)

inline static bool is_closed_desc(const FDESC* fd) {
    if (!fd) return true;
    if (fd->pipe) return false;  // pipe fd — always open until explicitly closed
    if (fd->fp == FD_NO_FILE) return true;
    return (intptr_t)fd->fp > 2 /* stderr */ && fd->fp->obj.fs == 0;
}
