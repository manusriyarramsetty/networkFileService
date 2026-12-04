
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


//fixed values for testing   @anaajesh --> pretty sure all of these match documentation but we can alter for testing purposes
#define MAX_CONNECTIONS 10
#define BACKLOG 16  //the backlog connections that OS will allow to queue up before refusing new connections
#define INITIAL_BUFFER_SIZE 1024
#define MAX_MESSAGE_SIZE (64*1024*1024) //64MB
#define MAX_NAME_LENGTH 255 // linux doesnt accept longer
#define MAX_DIGITS 32 //leading zeros are allowed
#define MAX_BUFFER_SIZE (MAX_MESSAGE_SIZE + 2 * MAX_DIGITS + 16) //for grow

static int directory_fd = -1;  //holds the directory file descriptor

struct msg{
    char type[3]; //LI,OP,...
    char mode; //R,W
    int fd;
    long count; //RE:bytes requested; WR:number of data bytes
    char name[MAX_NAME_LENGTH + 1]; //+1 for null terminator
    const char *data; //for write only points into the data buffer
};

struct client{
    int sockfd;
    char *buffer;
    size_t len;
    size_t capacity;
}; //ts was straight autofill so dk if it is correct yet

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
    while (1) {
        int client_fd = accept(listener_fd, NULL, NULL);

        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }

            perror("accept");
            break;
        }

        close(client_fd);
    }

    close(listener_fd);
    close(directory_fd);

    return 0;
}