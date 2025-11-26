# HPC_Project

**Next generation file transfer**

A High-Performance Computing (HPC) project focused on optimized file transfer mechanisms using modern distributed computing technologies.

## Overview

This repository contains implementations and experiments for advanced file transfer techniques in HPC environments, leveraging MPI (Message Passing Interface), RDMA (Remote Direct Memory Access), and machine learning optimization strategies.

## Project Structure

The project is organized into several key components:

### Communication Protocols

- **MPI_IO** - Message Passing Interface I/O operations for distributed file transfer
- **MPI_RMA** - MPI Remote Memory Access implementations for one-sided communication
- **RDMA_Send_Recv** - RDMA Send/Receive operations for efficient network communication
- **RDMA_Udp** - RDMA over UDP protocol implementations
- **RDMA_Write** - RDMA Write operations for direct memory writes
- **RDMA_Write_rails** - Advanced RDMA Write implementations with rail optimization

### Specialized Implementations

- **MP6_On_Network_Sim** - Network simulation and performance analysis tools
- **ML-Opt** - Machine Learning-based optimization for file transfer performance

## Technologies

- **Language**: C++
- **Primary Focus**: High-Performance Computing, Distributed Systems
- **Key Technologies**: MPI, RDMA, Network I/O, Performance Optimization

## Getting Started

### Prerequisites

- C++ compiler supporting C++11 or later
- MPI library (e. g., OpenMPI or MPICH)
- RDMA capable network interface (for RDMA implementations)
- Linux/Unix environment

### Building

Navigate to the specific module directory and build according to its documentation:

```bash
cd <module_directory>
# Refer to module-specific build instructions
