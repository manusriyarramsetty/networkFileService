
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>      // memchr, memcpy, memmove, strcmp, memset
#include <errno.h>       // errno, EINTR
#include <limits.h>      // INT_MAX, LONG_MAX
#include <unistd.h>      // read, write, close
#include <fcntl.h>       // open, O_RDONLY, O_DIRECTORY
#include <signal.h>      // signal, SIGPIPE, SIG_IGN
#include <pthread.h>     // pthread_create, pthread_detach
#include <sys/types.h>   // ssize_t and other system types
#include <sys/socket.h>  // socket, bind, listen, accept, setsockopt
#include <netdb.h>       // getaddrinfo, freeaddrinfo, struct addrinfo
#include <dirent.h>      // DIR, fdopendir, readdir, closedir
#include <sys/stat.h>    // struct stat, fstat, S_ISREG
#include <stdint.h>      // SIZE_MAX

/*hello manusri. okay, so far, i set up the server so it can start on a specified port, 
  opened the target directory, and it can like accept multiple client connections using threads,
  and communicate with clients. i also implemented the message parsing and
  buffer handling, and like the OK, ER, and TX stuff and rseponses
  responses. The LI command is also working also lists the
  files in the directory. so u gotta implement like OP, CL, RE, and WR in the same way
  so the server can actually open, close, read, and write etc files, and tracking
  lmk if u got questions but i tried including comments js use chat to understand
  ts fuckass code. i made a test file i tested all the code alr it should be good 
  testing for this lab so annoying, at this point of the code we have to test with multiple
  terminals and stuff like that. chat was very useful for that. 
 */

//fixed values for testing   @anaajesh --> pretty sure all of these match documentation but we can alter for testing purposes
#define MAX_CONNECTIONS 10
#define BACKLOG 16  //the backlog connections that OS will allow to queue up before refusing new connections
#define INITIAL_BUFFER_SIZE 1024
#define MAX_MESSAGE_SIZE (64*1024*1024) //64MB
#define MAX_NAME_LENGTH 255 // linux doesnt accept longer
#define MAX_DIGITS 32 //leading zeros are allowed
#define MAX_BUFFER_SIZE (MAX_MESSAGE_SIZE + 2 * MAX_DIGITS + 16) //for grow

#define ERR_UNKNOWN        "00" 
#define ERR_MALFORMED      "01" 
#define ERR_FILE_UNKNOWN   "10" 
#define ERR_NOT_FOUND      "11" 
#define ERR_NOT_OPEN       "12" 
#define ERR_OPEN_READING   "13" 
#define ERR_OPEN_WRITING   "14"

static pthread_mutex_t client_mutex = PTHREAD_MUTEX_INITIALIZER; //for counting number of connected clients 
static int active_connections = 0;

static int directory_fd = -1;  //holds the directory file descriptor

struct msg{
    char type[3]; //LI,OP,...
    char mode; //R,W
    int fd;
    long count; //RE:bytes requested; WR:number of data bytes
    char name[MAX_NAME_LENGTH + 1]; //+1 for null terminator
    const char *data; //for write only points into the data buffer
};

struct open_file { 
    int client_fd;      
    int real_fd;   
    char mode; 
    char name[MAX_NAME_LENGTH + 1]; 
}; 

struct client{
    int sockfd;   
    char *buffer;   
    size_t len;
    size_t capacity;        
    struct open_file *files;
    size_t nfiles;
    size_t files_cap;
}; 

struct file_state {
    int readers;
    int writers;
    int writer; // 0 if not open for writing, 1 if open for writing
    struct file_state *next;  
    char name[MAX_NAME_LENGTH + 1]; 
};

static pthread_mutex_t files_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct file_state *open_files = NULL;

//------SENDING THE REPLIES----

static int write_all(int fd, const void *buf, size_t n){
    const char *ptr = buf;//--> walking through the buffer with a pointer
    while (n > 0) {
        ssize_t written = write(fd, ptr, n);
        if (written < 0) {
            if (errno == EINTR) {
                continue; //tetrying on interrupt bc prgram sometimes gets interrupted by signals
            }
            return -1; //error
        }

        if (written == 0) {
            return -1;
        }
        ptr += written;
        n -= (size_t)written;
    }
    return 0; // if it gets to this points its jsut assumes that everythign went smothly
}

//send OK|
static int send_OK(struct client *client) {
    const char *msg = "OK|";
    return write_all(client->sockfd, msg, strlen(msg));
}

// SEND ER|<error code>|
static int send_ERROR(struct client *client, const char *code) {
    char out[16];

    int n = snprintf(out, sizeof(out), "ER|%s|", code);

    if (n < 0 || (size_t)n >= sizeof(out)) {
        return -1;
    }

    return write_all(client->sockfd, out, (size_t)n);
}

//send TX|<len>|<body>
static int send_TX(struct client *client, const char *data, size_t len) {
    char header[32];
    int n = snprintf(header, sizeof(header), "TX|%zu|", len);

    if (n < 0 || (size_t)n >= sizeof(header)) {
        return -1;
    }

    if (write_all(client->sockfd, header, (size_t)n) < 0) return -1;
    if (write_all(client->sockfd, data, len) < 0) return -1;
    return write_all(client->sockfd, "|", 1);
}

//getting the messages out of the received buffer
static int read_field(const char *buf, size_t len, size_t *pos,
                      size_t maxlen, const char **start, size_t *flen) {
    if (*pos > len) return -1;

    const char *s = buf + *pos;
    size_t available = len - *pos;
    size_t limit = available < maxlen + 1 ? available : maxlen + 1;
    const char *bar = memchr(s, '|', limit);

    if (bar == NULL) return available > maxlen ? -1 : 0;

    *start = s;
    *flen = (size_t)(bar - s);
    *pos += *flen + 1;

    return 1;
}

//gettign the next frild and stop parsing if its incomplete or invalid
#define NEXT_FIELD(maxlen)                                                  \
    do {                                                                    \
        int r_ = read_field(c->buffer, c->len, &pos, (maxlen), &f, &n);     \
        if (r_ != 1) return r_;                                             \
    } while (0)

static int parse_number(const char *s, size_t n, long max, long *out) {

    // Reject empty fields or invalid arguments
    if (n == 0 || s == NULL || out == NULL || max < 0) {
        return -1;
    }

    long value = 0;

    for (size_t i = 0; i < n; i++) {

        //make sure the character is a digit
        if (s[i] < '0' || s[i] > '9') {
            return -1;
        }

        int digit = s[i] - '0';

        if (value > max / 10 ||
            (value == max / 10 && digit > max % 10)) {
            return -1;
        }
        value = value * 10 + digit;
    }

    // Store the final result
    *out = value;

    return 0;
}

    
// tries to pull a complete message from the front of c->buf.
// Returns  1  message parsed into *m; *used = how many bytes it occupied
//          0  the buffer holds only part of a message: read more first
//         -1  the bytes at the front are not a legal message
static int parse_message(struct client *c, struct msg *m, size_t *used) {
    memset(m, 0, sizeof(*m)); // FIX: clear previous message data

    size_t pos = 0; // field parsing position
    const char *f;  // pointer to start of field
    size_t n;       // length of field
    long num;

    NEXT_FIELD(2);
    if(n != 2) return -1; //always has to be exactly 2 chars for the type
    memcpy(m->type, f, 2);
    m->type[2] = '\0';

    if (strcmp(m->type, "LI") == 0) {
        //nothign to do here
    }
    else if (strcmp(m->type, "OP") == 0) {
        NEXT_FIELD(1);
        if (n != 1 || (f[0] != 'R' && f[0] != 'W'))
            return -1;
        m->mode = f[0];

        NEXT_FIELD(MAX_DIGITS);
        if (parse_number(f, n, INT_MAX, &num) < 0) return -1;
        m->fd = (int)num;

        NEXT_FIELD(MAX_NAME_LENGTH);
        if (n == 0 || memchr(f, '/', n) || memchr(f, '\0', n))
            return -1;
        memcpy(m->name, f, n);
        m->name[n] = '\0';
    }else if (strcmp(m->type, "CL") == 0) {
        NEXT_FIELD(MAX_DIGITS);
        if (parse_number(f, n, INT_MAX, &num) < 0)
            return -1;
        m->fd = (int)num;
    }else if (strcmp(m->type, "RE") == 0) {
        NEXT_FIELD(MAX_DIGITS);
        if (parse_number(f, n, INT_MAX, &num) < 0)
            return -1;
        m->fd = (int)num;

        NEXT_FIELD(MAX_DIGITS);
        if (parse_number(f, n, LONG_MAX, &num) < 0)
            return -1;
        m->count = num;
    }else if (strcmp(m->type, "WR") == 0) {
        NEXT_FIELD(MAX_DIGITS);
        if (parse_number(f, n, INT_MAX, &num) < 0) //file descriptor
            return -1;
        m->fd = (int)num;

        NEXT_FIELD(MAX_DIGITS);
        if (parse_number(f, n, MAX_MESSAGE_SIZE, &num) < 0) //message length
            return -1;
        m->count = num;

        if (c->len - pos < (size_t)m->count + 1)
            return 0; //incomplete message

        m->data = c->buffer + pos;
        if(c->buffer[pos + (size_t)m->count] != '|')
            return -1; //invalid message
        pos += (size_t)m->count + 1;
    }else{
        return -1; //invalid message type
    }

    *used = pos;
    return 1; //success
}

static void consume(struct client *c, size_t used) {
    if (used < c->len) {
        memmove(c->buffer, c->buffer + used, c->len - used);
    }
    c->len -= used;
}

// doubles buffer when full, returns 0 if success, -1 if memory not enough
//also returns 0 if successful, -1 if the message is too large or memory runs out.
static int grow(struct client *c) {

    if (c == NULL || c->len > c->capacity) {
        return -1;
    }

    
    //make sure buffer dont blow tf up
    if (c->capacity >= MAX_BUFFER_SIZE) {
        return -1;
    }

    size_t new_capacity;

    // If there is no buffer yet, start with the initial size.If doubling would exceed the
    //maximum, just use the maximum. Otherwise, double the capacity.
    if (c->capacity == 0) {
        new_capacity = INITIAL_BUFFER_SIZE;
    }
    else if (c->capacity > MAX_BUFFER_SIZE / 2) {
        new_capacity = MAX_BUFFER_SIZE;
    }
    else {
        new_capacity = c->capacity * 2;
    }
    char *temp = realloc(c->buffer, new_capacity);

    if (temp == NULL) {
        return -1;
    }

    c->buffer = temp;
    c->capacity = new_capacity;

    return 0;
}

//finding a files entry in the big table 
//the caller has to hold files_mutex before calling this function for thread safety.
static struct file_state *find_state(const char *name) {
    for (struct file_state *s = open_files; s != NULL; s = s->next) {
        if (strcmp(s->name, name) == 0) return s;
    }
    return NULL;
}

//trying to register that a client is opening a file. 
//If the file is already open for writing or if the client is trying to open it for writing while it is already open for reading = error code 
//else it registers the new open state and returns NULL for success 
//again caller needs to hold files_mutex before calling 
static const char *acquire_file(const char *name, char mode) {
    const char *err = NULL;
    pthread_mutex_lock(&files_mutex);
    struct file_state *s = find_state(name);
    if (s != NULL && s->writer) {
        err = ERR_OPEN_WRITING;
    } else if (mode == 'W' && s != NULL && s->readers > 0) {
        err = ERR_OPEN_READING;
    } else {
        if (s == NULL) {
            s = calloc(1, sizeof(*s));
            if (s == NULL) {
                err = ERR_UNKNOWN;
            } else {
                strcpy(s->name, name);
                s->next = open_files;
                open_files = s;
            }
        }
        if (err == NULL) {
            if (mode == 'R') s->readers++;
            else s->writer = 1;
        }
    }
    pthread_mutex_unlock(&files_mutex);
    return err;
}

// if a client closed `name`, which it had open in `mode`
static void release_file(const char *name, char mode) {
    pthread_mutex_lock(&files_mutex);
    struct file_state **link = &open_files;
    while (*link != NULL && strcmp((*link)->name, name) != 0) {
        link = &(*link)->next;
    }
    struct file_state *s = *link;
    if (s != NULL) {
        if (mode == 'R') s->readers--;
        else s->writer = 0;
        if (s->readers == 0 && !s->writer) {
            *link = s->next;
            free(s);
        }
    }
    pthread_mutex_unlock(&files_mutex);
}

//'w' open for writing 'r' open for reading '-' not open
static char file_status(const char *name) {
    char status = '-';
    pthread_mutex_lock(&files_mutex);
    struct file_state *s = find_state(name);
    if (s != NULL) {
        if (s->writer) status = 'w';
        else if (s->readers > 0) status = 'r';
    }
    pthread_mutex_unlock(&files_mutex);
    return status;
}

//each clients own status and table 
static struct open_file *find_open(struct client *c, int client_fd) {
    for (size_t i = 0; i < c->nfiles; i++) {
        if (c->files[i].client_fd == client_fd) return &c->files[i];
    }
    return NULL;
}

//dd an entry to the clients table 0 = ok -1 = no memory
static int add_open(struct client *c, int client_fd, int real_fd, char mode, const char *name) {
    if (c->nfiles == c->files_cap) {
        size_t new_cap = c->files_cap == 0 ? 8 : c->files_cap * 2;
        struct open_file *temp = realloc(c->files, new_cap * sizeof(*temp));
        if (temp == NULL) return -1;
        c->files = temp;
        c->files_cap = new_cap;
    }
    struct open_file *f = &c->files[c->nfiles++];
    f->client_fd = client_fd;
    f->real_fd = real_fd;
    f->mode = mode;
    strcpy(f->name, name);
    return 0;
} 

//clsoe the entry in the table and delte it from the clients table
static void close_open(struct client *c, struct open_file *f) {
    close(f->real_fd);
    release_file(f->name, f->mode);
    *f = c->files[c->nfiles - 1];
    c->nfiles--;
}

// OP|mode|fd|name| 
static int open_file(struct client *c, struct msg *m) {
    // if the client uses this same descriptor number for another file
    if (find_open(c, m->fd) != NULL) {
        return send_ERROR(c, ERR_MALFORMED);
    } 
    //reserve our access
    const char *err = acquire_file(m->name, m->mode);
    if (err != NULL) {
        return send_ERROR(c, err);
    }
    int real_fd;
    if (m->mode == 'R') {
        real_fd = openat(directory_fd, m->name, O_RDONLY);
    } else {
        real_fd = openat(directory_fd, m->name, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    }
    if (real_fd < 0) {
        int saved = errno;
        release_file(m->name, m->mode);
        return send_ERROR(c, saved == ENOENT ? ERR_NOT_FOUND : ERR_FILE_UNKNOWN);
    }
    // only regular files should be opened not random directories like "." or "..")
    struct stat st;
    if (fstat(real_fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(real_fd);
        release_file(m->name, m->mode);
        return send_ERROR(c, ERR_FILE_UNKNOWN);
    }
    if (add_open(c, m->fd, real_fd, m->mode, m->name) < 0) {
        close(real_fd);
        release_file(m->name, m->mode);
        return send_ERROR(c, ERR_UNKNOWN);
    }
    return send_OK(c);
}

// CL|fd|
static int close_file(struct client *c, struct msg *m) {
    struct open_file *f = find_open(c, m->fd);
    if (f == NULL) {
        return send_ERROR(c, ERR_NOT_OPEN);
    }
    close_open(c, f);
    return send_OK(c);
}

// RE|fd|count|
static int read_file(struct client *c, struct msg *m) {
    struct open_file *f = find_open(c, m->fd);
    if (f == NULL || f->mode != 'R') {
        return send_ERROR(c, ERR_NOT_OPEN);
    }
    size_t want = (size_t)m->count;
    if (want > MAX_MESSAGE_SIZE) want = MAX_MESSAGE_SIZE;
    char *data = malloc(want > 0 ? want : 1);
    if (data == NULL) {
        return send_ERROR(c, ERR_UNKNOWN);
    }
    size_t got = 0;
    while (got < want) {
        ssize_t r = read(f->real_fd, data + got, want - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(data);
            return send_ERROR(c, ERR_FILE_UNKNOWN);
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    int result = send_TX(c, data, got); 
    free(data);
    return result;
}

// WR|fd|len|data|
static int write_file(struct client *c, struct msg *m) {
    struct open_file *f = find_open(c, m->fd);
    if (f == NULL || f->mode != 'W') {
        return send_ERROR(c, ERR_NOT_OPEN);
    }
    if (write_all(f->real_fd, m->data, (size_t)m->count) < 0) {
        return send_ERROR(c, ERR_FILE_UNKNOWN);
    }
    return send_OK(c);
}


static int list_directory(struct client *c) {
    int copy_fd = openat(directory_fd, ".", O_RDONLY | O_DIRECTORY);

    if (copy_fd < 0) {
        return send_ERROR(c, "10");
    }

    DIR *dir = fdopendir(copy_fd);

    if (dir == NULL) {
        close(copy_fd);
        return send_ERROR(c, "10");
    }

    char *listing = NULL;
    size_t len = 0;
    size_t capacity = 0;

    struct dirent *entry;

    while (1) {
        errno = 0;
        entry = readdir(dir);

        if (entry == NULL) {
            if (errno != 0) {
                free(listing);
                closedir(dir);
                return send_ERROR(c, "10");
            }
            break;
        }

        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        size_t name_len = strlen(entry->d_name);

        if (len > SIZE_MAX - 3 || name_len > SIZE_MAX - len - 3) {
            free(listing);
            closedir(dir);
            return send_ERROR(c, "10");
        }

        size_t needed = len + name_len + 3;

        if (needed > capacity) {
            size_t new_capacity;

            if (capacity == 0) {
                new_capacity = INITIAL_BUFFER_SIZE;
            }
            else if (capacity > SIZE_MAX / 2) {
                new_capacity = needed;
            }
            else {
                new_capacity = capacity * 2;
            }

            if (new_capacity < needed) {
                new_capacity = needed;
            }

            char *temp = realloc(listing, new_capacity);

            if (temp == NULL) {
                free(listing);
                closedir(dir);
                return send_ERROR(c, "10");
            }

            listing = temp;
            capacity = new_capacity;
        }

        // '-' means the file is not currently open
        listing[len++] = '-';
        listing[len++] = ' ';

        memcpy(listing + len, entry->d_name, name_len);
        len += name_len;

        listing[len++] = '\n';
    }

    closedir(dir);

    int result = send_TX(c, listing, len);

    free(listing);

    return result;
}

//calling handler for one parsed message 
static int dispatch(struct client *c, struct msg *m) {
    if (strcmp(m->type, "LI") == 0) return list_directory(c);
    if (strcmp(m->type, "OP") == 0) return open_file(c, m);
    if (strcmp(m->type, "CL") == 0) return close_file(c, m);
    if (strcmp(m->type, "RE") == 0) return read_file(c, m);
    return write_file(c, m);
}

static void *handle_client(void *arg) {
    int client_fd = *(int *)arg;
    free(arg);

    struct client c;
    memset(&c, 0, sizeof(c));
    c.sockfd = client_fd;

    while (1) {
        //make sure there is room in the buffer
        if (c.len == c.capacity) {
            if (grow(&c) < 0) {
                send_ERROR(&c, "01");
                break;
            }
        }

        //receive data from the client
        ssize_t received = read(c.sockfd, c.buffer + c.len,
                                c.capacity - c.len);

        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        if (received == 0) {
            break;
        }

        c.len += (size_t)received;

        //process complete messages in the buffer
        while (c.len > 0) {
            struct msg m;
            size_t used = 0;

            int result = parse_message(&c, &m, &used);

            if (result == 0) {
                break; //need more data
            }

            if (result < 0) {
                send_ERROR(&c, "01");
                goto cleanup;
            }

            if (strcmp(m.type, "LI") == 0) {
                if (list_directory(&c) < 0) {
                    goto cleanup;
                }
            } else {
                printf("Received request: %s\n", m.type);
                fflush(stdout);
            }

            consume(&c, used);

        }
    }

cleanup:
    free(c.buffer);
    close(c.sockfd);

    pthread_mutex_lock(&client_mutex);
    active_connections--;
    pthread_mutex_unlock(&client_mutex);

    return NULL;
}

int main(int argc, char *argv[]) {

    //correct num of arrs
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <port> <directory>\n", argv[0]);
        return 1;
    }

    //retrieve command-line arguments
    long parsed_port;

    if (parse_number(argv[1], strlen(argv[1]), 65535, &parsed_port) < 0
        || parsed_port < 1) {
        fprintf(stderr, "Invalid port number\n");
        return 1;
    }

    int port = (int)parsed_port;
    char *directory = argv[2];

    //opening the directoryyy
    directory_fd = open(directory, O_RDONLY | O_DIRECTORY);

    if (directory_fd < 0) {
        perror("open directory");
        return 1;
    }

    //prepare the socket address information
    struct addrinfo hints;
    struct addrinfo *server_info;
    struct addrinfo *p;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    int status = getaddrinfo(NULL, argv[1], &hints, &server_info);

    if (status != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(status));
        close(directory_fd);
        return 1;
    }

    //create the socket and bind it to the port
    int listener_fd = -1;
    int yes = 1;

    for (p = server_info; p != NULL; p = p->ai_next) {
        listener_fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);

        if (listener_fd < 0) {
            continue;
        }

        setsockopt(listener_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

        if (bind(listener_fd, p->ai_addr, p->ai_addrlen) == 0) {
            break;
        }

        close(listener_fd);
        listener_fd = -1;
    }

    freeaddrinfo(server_info);

    if (listener_fd < 0) {
        perror("Could not bind socket");
        close(directory_fd);
        return 1;
    }

    //start listening for incoming connections
    if (listen(listener_fd, BACKLOG) < 0) {
        perror("listen");
        close(listener_fd);
        close(directory_fd);
        return 1;
    }

    //ignore SIGPIPE if a client disconnects unexpectedly
    signal(SIGPIPE, SIG_IGN);

    printf("Network file server listening...\n");
    printf("Port: %d\n", port);
    printf("Directory: %s\n", directory);
    fflush(stdout);

    //temporarily accept and close connections while testing
    //accept incoming client connections
    while (1) {
        int client_fd = accept(listener_fd, NULL, NULL);

        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }

            perror("accept");
            break;
        }

        pthread_mutex_lock(&client_mutex);

        if (active_connections >= MAX_CONNECTIONS) {
            pthread_mutex_unlock(&client_mutex);
            close(client_fd);
            continue;
        }

        active_connections++;

        pthread_mutex_unlock(&client_mutex);

        int *client_arg = malloc(sizeof(int));

        if (client_arg == NULL) {
            pthread_mutex_lock(&client_mutex);
            active_connections--;
            pthread_mutex_unlock(&client_mutex);

            close(client_fd);
            continue;
        }

        *client_arg = client_fd;

        pthread_t thread;
        int status = pthread_create(&thread, NULL, handle_client, client_arg);

        if (status != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(status));

            free(client_arg);
            close(client_fd);

            pthread_mutex_lock(&client_mutex);
            active_connections--;
            pthread_mutex_unlock(&client_mutex);

            continue;
        }

        pthread_detach(thread);
    }

    close(listener_fd);
    close(directory_fd);

    return 0;
}