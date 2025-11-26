#include <mpi.h>
#include <iostream>
#include <cstring>
using namespace std;

int main(int argc, char *argv[]) {
    MPI_Init(&argc, &argv);

    int rank, size;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &size);

    if (size < 2) {
        if (rank == 0)
            cerr << "Run with at least 2 ranks!" << endl;
        MPI_Finalize();
        return 0;
    }

    // =========== BUFFER SETTINGS ============
    if (argc > 1) {
        buf_size = strtoull(argv[1], NULL, 10);
    }

    char *local_buf = new char[buf_size];
    memset(local_buf, 'X', buf_size);  // data to send

    char *target_buf = new char[buf_size];
    memset(target_buf, '-', buf_size); // before write
    // ========================================

    MPI_Win win;
    MPI_Win_create(target_buf, buf_size, sizeof(char),
                   MPI_INFO_NULL, MPI_COMM_WORLD, &win);

    MPI_Win_fence(0, win); // Start RMA epoch

    if (rank == 0) {
        cout << "Rank 0: Sending 10 MB to Rank 1 using MPI_Put..." << endl;
        MPI_Put(local_buf, buf_size, MPI_CHAR,
                1, 0, buf_size, MPI_CHAR, win);
    }

    MPI_Win_fence(0, win); // End RMA epoch

    if (rank == 1) {
        cout << "Rank 1: Received data. Checking..." << endl;

        // Check if buffer is filled with 'X'
        bool ok = true;
        for (size_t i = 0; i < buf_size; i++) {
            if (target_buf[i] != 'X') {
                ok = false;
                break;
            }
        }

        if (ok)
            cout << "Rank 1: SUCCESS — 10 MB received correctly!" << endl;
        else
            cout << "Rank 1: FAILURE — incorrect data!" << endl;
    }

    MPI_Win_free(&win);
    delete[] local_buf;
    delete[] target_buf;

    MPI_Finalize();
    return 0;
}
