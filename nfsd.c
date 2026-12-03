#include <stdio.h>
#include <stdlib.h>

int main(int argc, char *argv[]) {

    //correct num of arrs
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <port> <directory>\n", argv[0]);
        return 1;
    }

    //retrieve command-line arguments
    int port = atoi(argv[1]);
    char *directory = argv[2];

    //validate port number
    if (port < 1 || port > 65535) {
        fprintf(stderr, "Invalid port number\n");
        return 1;
    }

    printf("Starting network file server...\n");
    printf("Port: %d\n", port);
    printf("Directory: %s\n", directory);

    return 0;
}
